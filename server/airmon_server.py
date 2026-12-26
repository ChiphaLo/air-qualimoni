#!/usr/bin/env python3
"""室内空气监测仪数据服务器。

接收设备上传的均值记录（协议见 firmware/components/am_core/include/am_upload.h），存进 SQLite，
并提供查看数据的网页和 JSON 接口。只用 Python 标准库（3.8 及以上），没有第三方依赖。

    python airmon_server.py --token <上传令牌>
    然后用浏览器打开 http://<服务器地址>:8080/

接口：
    POST /api/v1/ingest            设备上传（Bearer 令牌）
    GET  /api/v1/devices           设备列表与各自最新一条记录
    GET  /api/v1/series            按时间段聚合的曲线：device, from, to（Unix 秒）, points, tz
    GET  /api/v1/summary           时间段汇总：各项统计与分级占比、与前期对比、走势、分布、日内规律、相关性、
                                   超标 / 反常时段、换气估算；device, from, to, tz
    GET  /api/v1/export.csv        导出记录：device, from, to；step=3600 / 86400 导出每小时 / 每日平均（配合 tz）
    POST /api/v1/devices/<id>      改设备显示名称：{"name": "客厅"}
    GET  /api/v1/update            服务器自身的版本与更新状态；check=1 立即向 GitHub 查一次
    POST /api/v1/update            更新服务器（设了网页密码时凭网页登录，否则要 Bearer 令牌）
    GET  /healthz                  存活检查（不需要登录）
"""
from __future__ import annotations

import argparse
import base64
import hmac
import json
import logging
import math
import os
import re
import sqlite3
import sys
import threading
import time
from collections import OrderedDict
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from types import SimpleNamespace
from urllib.parse import parse_qs, unquote, urlsplit

import airmon_analysis as an
import airmon_update

VERSION = "0.5.0"

METRICS = ("pm1", "pm25", "pm4", "pm10", "co2", "t", "rh", "voc", "nox")
# 传感器量程（SPS30 / SCD41 / SHT40 / SGP41）。超出量程的数当作缺测，免得一个坏点把图表撑坏
LIMITS = {
    "pm1": (0.0, 1000.0), "pm25": (0.0, 1000.0), "pm4": (0.0, 1000.0), "pm10": (0.0, 1000.0),
    "co2": (0.0, 40000.0), "t": (-40.0, 125.0), "rh": (0.0, 100.0), "voc": (0.0, 500.0), "nox": (0.0, 500.0),
}
# 与设备写存储卡、上传时的小数位一致
DECIMALS = {"pm1": 2, "pm25": 2, "pm4": 2, "pm10": 2, "co2": 1, "t": 2, "rh": 2, "voc": 1, "nox": 1}

# 分级与设备一致（firmware/components/am_core/src/am_level.c）：v < b1 优，< b2 良，< b3 较差，否则很差
THRESH = {"pm1": (35.0, 75.0, 115.0), "pm25": (35.0, 75.0, 115.0), "pm4": (35.0, 75.0, 115.0),
          "pm10": (50.0, 150.0, 250.0), "co2": (800.0, 1200.0, 2000.0), "voc": (150.0, 250.0, 400.0),
          "nox": (20.0, 150.0, 300.0)}
# 温湿度按舒适区间：优区间（含端点）、良区间，其余较差
BANDS = {"t": (18.0, 26.0, 16.0, 28.0), "rh": (40.0, 60.0, 30.0, 70.0)}
OVERALL = ("pm25", "pm10", "co2", "voc", "nox")         # 综合分级取这几项里最差的一级
EPISODE_METRICS = ("pm25", "pm10", "co2", "voc", "nox")  # 统计"较差"及以上的连续时段
CORR_METRICS = ("pm25", "pm10", "co2", "t", "rh", "voc", "nox")
EPISODE_GAP_S = 180        # 两条超标记录相隔不超过这么久，算同一段
EPISODE_HOLD = 0.9         # 超标后回落到阈值的九成以下才算结束，免得在阈值上下抖动时碎成很多段……
EPISODE_HOLD_S = 1800      # ……但一直停在九成到阈值之间超过这么久，也算结束
MAX_EPISODES = 20
# 反常时段：与平时同一时刻比。数值是这项指标有意义的最小起伏，超出平时 4 倍起伏才算
ANOMALY_FLOOR = {"pm25": 5.0, "co2": 60.0, "t": 0.6, "rh": 3.0, "voc": 20.0, "nox": 4.0}
BASE_DAYS = 28             # 往前多取这么多天当"平时"
VENT_STEP_S = 300
VENT_MAX_SPAN_S = 31 * 86400  # 换气估算要读原始记录，只看时间段里最近一个月
LAG_HOURS = 62 * 24        # 错开几小时的相关性，只用最近两个月
TREND_MIN_COVER = 0.75     # 有四分之三以上数据的日子才拿来算走势，只有半天的平均不能和整天的比
PREV_MIN_COVER = 0.5       # 前期数据不到本期的一半就不对比
HEAT_MAX_SPAN_S = 62 * 86400  # 逐小时数据只在两个月以内给
TZ_MAX_MIN = 14 * 60
SUMMARY_CACHE = 32

TS_MIN = 1577836800        # 2020-01-01：更早的时间戳只可能是没对过时
FUTURE_SLACK_S = 3600      # 允许设备时钟比服务器快这么多
MAX_BODY = 1 << 20
MAX_RECORDS = 2000         # 设备每批 60 条，留足余量给补传工具
MAX_POINTS = 2000
MAX_SPAN_S = 400 * 86400
# 每条记录覆盖的秒数：固件在请求里用 period 给出（现为 20 s）；旧固件不带，按一分钟算
DEFAULT_PERIOD_S = 60
MAX_PERIOD_S = 3600
# 聚合段长只取这些"整"值，段的边界才会落在整点、整 10 分钟上
STEPS = (20, 60, 120, 180, 300, 600, 900, 1200, 1800, 3600, 7200, 10800, 21600, 43200, 86400)
DEVICE_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,31}")
NAME_MAX = 32

WEB_DIR = Path(__file__).resolve().parent / "web"
STATIC = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/index.html": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/theme.js": ("theme.js", "text/javascript; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
    "/favicon.svg": ("favicon.svg", "image/svg+xml"),
}
CSP = "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; frame-ancestors 'none'"

SCHEMA = """
CREATE TABLE IF NOT EXISTS devices (
    id TEXT PRIMARY KEY,
    name TEXT NOT NULL DEFAULT '',
    fw TEXT NOT NULL DEFAULT '',
    first_seen INTEGER NOT NULL,
    last_seen INTEGER NOT NULL,
    last_ip TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS records (
    device TEXT NOT NULL,
    ts INTEGER NOT NULL,
    pm1 REAL, pm25 REAL, pm4 REAL, pm10 REAL, co2 REAL, t REAL, rh REAL, voc REAL, nox REAL,
    dur INTEGER NOT NULL DEFAULT 60,
    PRIMARY KEY (device, ts)
) WITHOUT ROWID;
"""

# ── 预聚合 ──
# records 每 15 分钟聚成一行放进 rollup，每个 UTC 日的数值分布放进 histo；汇总和长时间段的曲线从这两张表算，
# 只有头尾不满一格的部分读原始记录。取 15 分钟是因为所有时区的零点都落在 15 分钟的整数倍上。
# records 一有改动，触发器就把那一格记进 dirty_*，用到时再重算；补传的旧数据、清理旧记录、直接改库都不会算错。
# 触发器存在库里，退回旧版服务器后写入的数据也照样被记下。
SLOT_S = 900
DAY_S = 86400
REBUILD_SLOTS = 14 * 96    # 每个事务最多重算这么多格，免得长时间占着写锁、耽误设备上传
REBUILD_DAYS = 7
BIN_W = {"pm1": 0.1, "pm25": 0.1, "pm4": 0.1, "pm10": 0.1, "co2": 1.0, "t": 0.1, "rh": 0.1, "voc": 1.0, "nox": 1.0}
SLOT_COLS = ["n", "dur"] + ["o%d" % k for k in range(5)] + [
    "%s_%s" % (m, c) for m in METRICS for c in ("n", "w", "s", "q", "lo", "hi", "l1", "l2", "l3", "l4")]

ROLLUP_SCHEMA = """
CREATE TABLE IF NOT EXISTS rollup (device TEXT NOT NULL, slot INTEGER NOT NULL, %s,
    PRIMARY KEY (device, slot)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS histo (device TEXT NOT NULL, day INTEGER NOT NULL, m INTEGER NOT NULL, bin INTEGER NOT NULL,
    w INTEGER NOT NULL, PRIMARY KEY (device, day, m, bin)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS dirty_slot (device TEXT NOT NULL, slot INTEGER NOT NULL, PRIMARY KEY (device, slot)) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS dirty_day (device TEXT NOT NULL, day INTEGER NOT NULL, PRIMARY KEY (device, day)) WITHOUT ROWID;
""" % ", ".join(SLOT_COLS) + "".join("""
CREATE TRIGGER IF NOT EXISTS records_%s AFTER %s ON records BEGIN%s
END;
""" % (ev[:3], ev.upper(), "".join("""
    INSERT INTO dirty_%s SELECT %s.device, %s.ts/%d WHERE NOT EXISTS
        (SELECT 1 FROM dirty_%s WHERE device=%s.device AND %s=%s.ts/%d);""" % (t, r, r, size, t, r, t, r, size)
    for r in rows for t, size in (("slot", SLOT_S), ("day", DAY_S))))
    for ev, rows in (("insert", ("NEW",)), ("update", ("OLD", "NEW")), ("delete", ("OLD",))))
SEEDED = 1                 # PRAGMA user_version：已有的记录都登记进 dirty_* 之后置为 1

log = logging.getLogger("airmon")


class HttpError(Exception):
    def __init__(self, status: int, message: str):
        super().__init__(message)
        self.status = status
        self.message = message


# ── 上传解析 ──────────────────────────────────────────────

def _value(v, key):
    """null → None；不是数 → ValueError（整条记录作废）；超量程 → None"""
    if v is None:
        return None
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise ValueError(key)
    v = float(v)
    lo, hi = LIMITS[key]
    if not math.isfinite(v) or v < lo or v > hi:
        return None
    return v


def parse_upload(body: bytes, now: int):
    """返回 (device, fw, rows, skipped)。整个请求不合法时抛 HttpError(400)；
    单条记录不合法只跳过它——否则设备会对同一批数据无限重试，后面的数据也传不上来。"""
    try:
        doc = json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        raise HttpError(400, "请求体不是合法的 JSON")
    if not isinstance(doc, dict):
        raise HttpError(400, "请求体应为 JSON 对象")
    device = doc.get("device")
    if not isinstance(device, str) or not DEVICE_RE.fullmatch(device):
        raise HttpError(400, "device 字段无效")
    fw = doc.get("fw")
    fw = fw[:32] if isinstance(fw, str) else ""
    period = doc.get("period", DEFAULT_PERIOD_S)
    if isinstance(period, bool) or not isinstance(period, int) or not 1 <= period <= MAX_PERIOD_S:
        raise HttpError(400, "period 字段无效")
    recs = doc.get("records")
    if not isinstance(recs, list):
        raise HttpError(400, "records 应为数组")
    if len(recs) > MAX_RECORDS:
        raise HttpError(413, "一次最多 %d 条记录" % MAX_RECORDS)

    rows, skipped = [], 0
    for r in recs:
        try:
            ts = r["ts"]
            if isinstance(ts, bool) or not isinstance(ts, int) or ts < TS_MIN or ts > now + FUTURE_SLACK_S:
                raise ValueError("ts")
            rows.append((device, ts) + tuple(_value(r.get(k), k) for k in METRICS) + (period,))
        except (TypeError, KeyError, ValueError, AttributeError):
            skipped += 1
    return device, fw, rows, skipped


# ── 存储 ──────────────────────────────────────────────────

def _round(v, key):
    return None if v is None else round(v, DECIMALS[key])


def _mins(v):
    """按记录时长累加出来的分钟数：保留两位小数，整数就给整数"""
    v = round(v or 0, 2)
    return int(v) if v == int(v) else v


def _level_sql(m):
    """一条记录在指标 m 上的分级：0 缺测，1 优 … 4 很差"""
    if m in BANDS:
        gl, gh, fl, fh = BANDS[m]
        return ("(CASE WHEN {m} IS NULL THEN 0 WHEN {m} BETWEEN {gl!r} AND {gh!r} THEN 1 "
                "WHEN {m} BETWEEN {fl!r} AND {fh!r} THEN 2 ELSE 3 END)").format(m=m, gl=gl, gh=gh, fl=fl, fh=fh)
    b1, b2, b3 = THRESH[m]
    return ("(CASE WHEN {m} IS NULL THEN 0 WHEN {m} < {b1!r} THEN 1 WHEN {m} < {b2!r} THEN 2 "
            "WHEN {m} < {b3!r} THEN 3 ELSE 4 END)").format(m=m, b1=b1, b2=b2, b3=b3)


def level_of(m, v):
    if v is None:
        return 0
    if m in BANDS:
        gl, gh, fl, fh = BANDS[m]
        return 1 if gl <= v <= gh else 2 if fl <= v <= fh else 3
    b1, b2, b3 = THRESH[m]
    return 1 if v < b1 else 2 if v < b2 else 3 if v < b3 else 4


def _slot_sql(extra=""):
    """把 records 按 15 分钟聚成 rollup 的列。和、平方和都按记录时长加权；分级、时长的单位是秒"""
    inner = "ts,dur,%s,%s" % (",".join(METRICS), ",".join("%s AS l_%s" % (_level_sql(m), m) for m in METRICS))
    worst = "max(%s)" % ",".join("l_" + m for m in OVERALL)
    out = ["count(*)", "sum(dur)"] + ["sum((%s=%d)*dur)" % (worst, k) for k in range(5)]
    for m in METRICS:
        out += [x.format(m=m) for x in ("count({m})", "sum(({m} IS NOT NULL)*dur)", "sum({m}*dur)", "sum({m}*{m}*dur)",
                                        "min({m})", "max({m})")]
        out += ["sum((l_%s=%d)*dur)" % (m, k) for k in range(1, 5)]
    return ("SELECT %sts/%d AS slot,%s FROM (SELECT %s FROM records WHERE device=? AND ts>=? AND ts<?) GROUP BY slot"
            % (extra, SLOT_S, ",".join(out), inner))


def _wavg(m):
    return "sum({m}_s)/sum({m}_w)".format(m=m)


def _runs(xs, gap, most):
    """把升序的整数并成区间：相距不超过 gap 的归一段，每段不长于 most"""
    out = []
    for x in xs:
        if out and x - out[-1][1] <= gap and x - out[-1][0] < most:
            out[-1][1] = x
        else:
            out.append([x, x])
    return out


class Store:
    def __init__(self, path):
        self.path = str(path)
        self._write_lock = threading.Lock()
        self._cache_lock = threading.Lock()
        self._cache = OrderedDict()   # (device, t0, t1, tz) → (数据版本, 汇总结果)
        self._ver = {}                # 设备 → 写入次数；变了就说明缓存的汇总过期
        self._gen = 0                 # 清理旧记录时整体加一
        with closing(self._connect()) as c:
            c.execute("PRAGMA journal_mode=WAL")
            c.executescript(SCHEMA)
            c.executescript(ROLLUP_SCHEMA)
            # 旧库没有 dur 列：补上，已有的记录都是一分钟一条
            if "dur" not in [r[1] for r in c.execute("PRAGMA table_info(records)")]:
                c.execute("ALTER TABLE records ADD COLUMN dur INTEGER NOT NULL DEFAULT %d" % DEFAULT_PERIOD_S)
                c.commit()

    def _connect(self):
        c = sqlite3.connect(self.path, timeout=15)
        c.execute("PRAGMA synchronous=NORMAL")
        return c

    def _reader(self):
        """查询用的连接：每条语句各自提交，不占着旧快照——查询中途会补算预聚合，下一条语句要看得见"""
        c = sqlite3.connect(self.path, timeout=15, isolation_level=None)
        c.execute("PRAGMA temp_store=MEMORY")
        return c

    # ── 预聚合 ──
    def _seed(self, c):
        """第一次用这个库：把已有记录所在的格都登记为待算"""
        if c.execute("PRAGMA user_version").fetchone()[0] >= SEEDED:
            return
        with self._write_lock, closing(self._connect()) as c, c:
            c.execute("INSERT OR IGNORE INTO dirty_slot SELECT DISTINCT device,ts/%d FROM records" % SLOT_S)
            c.execute("INSERT OR IGNORE INTO dirty_day SELECT DISTINCT device,slot/%d FROM dirty_slot" % (DAY_S // SLOT_S))
            c.execute("PRAGMA user_version=%d" % SEEDED)

    def _rebuild(self, c, device, slots, days):
        """重算 [a, b) 两个区间里登记过的格和日。平时只有刚上传的那一格"""
        self._seed(c)
        for table, size, (a, b), most in (("slot", SLOT_S, slots, REBUILD_SLOTS), ("day", DAY_S, days, REBUILD_DAYS)):
            todo = [r[0] for r in c.execute("SELECT {0} FROM dirty_{0} WHERE device=? AND {0}>=? AND {0}<? ORDER BY {0}"
                                            .format(table), (device, a, b))]
            for lo, hi in _runs(todo, 4, most):
                with self._write_lock, closing(self._connect()) as w, w:
                    rng = (device, lo * size, (hi + 1) * size)
                    if table == "slot":
                        w.execute("DELETE FROM rollup WHERE device=? AND slot BETWEEN ? AND ?", (device, lo, hi))
                        w.execute("INSERT INTO rollup(device,slot,%s) %s" % (",".join(SLOT_COLS), _slot_sql("?,")),
                                  (device,) + rng)
                    else:
                        w.execute("DELETE FROM histo WHERE device=? AND day BETWEEN ? AND ?", (device, lo, hi))
                        for i, m in enumerate(METRICS):
                            w.execute("INSERT INTO histo SELECT ?,ts/%d AS d,%d,CAST(round(%s/%r) AS INTEGER) AS b,sum(dur) "
                                      "FROM records WHERE device=? AND ts>=? AND ts<? AND %s IS NOT NULL GROUP BY d,b"
                                      % (DAY_S, i, m, BIN_W[m], m), (device,) + rng)
                    w.execute("DELETE FROM dirty_{0} WHERE device=? AND {0} BETWEEN ? AND ?".format(table),
                              (device, lo, hi))

    def warm(self):
        """在后台把积压的格算完。升级后第一次启动时要处理全部历史，之后几乎没有事做"""
        with closing(self._reader()) as c:
            self._seed(c)
            for dev in [r[0] for r in c.execute("SELECT DISTINCT device FROM dirty_slot").fetchall()]:
                today = int(time.time()) // DAY_S
                self._rebuild(c, dev, (0, today * DAY_S // SLOT_S), (0, today))

    def _window(self, c, name, device, t0, t1):
        """建临时表 name：[t0, t1) 里每 15 分钟一行，列同 rollup；头尾不满一格的现算"""
        a, b = -(-t0 // SLOT_S), t1 // SLOT_S
        edges = [(t0, t1)] if a >= b else [(t0, a * SLOT_S), (b * SLOT_S, t1)]
        if a < b:
            self._rebuild(c, device, (a, b), (0, 0))
        cols = ",".join(SLOT_COLS)
        c.execute("CREATE TEMP TABLE %s AS SELECT slot,%s FROM rollup WHERE device=? AND slot>=? AND slot<?" % (name, cols),
                  (device, a, max(a, b)))
        for e0, e1 in edges:
            if e0 < e1:
                c.execute("INSERT INTO temp.%s %s" % (name, _slot_sql()), (device, e0, e1))

    def _bins(self, c, device, t0, t1):
        """[t0, t1) 里各项的数值分布：{指标: [(值, 秒数)]}，值按升序。分格宽度就是网页显示的精度"""
        a, b = -(-t0 // DAY_S), t1 // DAY_S
        parts = [(t0, t1)] if a >= b else [(t0, a * DAY_S), (b * DAY_S, t1)]
        acc = [{} for _ in METRICS]
        if a < b:
            self._rebuild(c, device, (0, 0), (a, b))
            for i, k, w in c.execute("SELECT m,bin,sum(w) FROM histo WHERE device=? AND day>=? AND day<? GROUP BY m,bin",
                                     (device, a, b)):
                acc[i][k] = w
        for e0, e1 in parts:
            if e0 >= e1:
                continue
            for i, m in enumerate(METRICS):
                for k, w in c.execute("SELECT CAST(round(%s/%r) AS INTEGER) AS b,sum(dur) FROM records "
                                      "WHERE device=? AND ts>=? AND ts<? AND %s IS NOT NULL GROUP BY b"
                                      % (m, BIN_W[m], m), (device, e0, e1)):
                    acc[i][k] = acc[i].get(k, 0) + w
        return {m: [(k * BIN_W[m], w) for k, w in sorted(acc[i].items())] for i, m in enumerate(METRICS)}

    def ingest(self, device, fw, rows, ip, now):
        cols = ",".join(METRICS + ("dur",))
        marks = ",".join("?" * (len(METRICS) + 3))
        upd = ",".join("%s=excluded.%s" % (m, m) for m in METRICS + ("dur",))
        sql = "INSERT INTO records(device,ts,%s) VALUES(%s) ON CONFLICT(device,ts) DO UPDATE SET %s" % (cols, marks, upd)
        with self._write_lock, closing(self._connect()) as c, c:
            c.executemany(sql, rows)
            c.execute(
                "INSERT INTO devices(id,fw,first_seen,last_seen,last_ip) VALUES(?,?,?,?,?) "
                "ON CONFLICT(id) DO UPDATE SET fw=excluded.fw,last_seen=excluded.last_seen,last_ip=excluded.last_ip",
                (device, fw, now, now, ip))
        with self._cache_lock:
            self._ver[device] = self._ver.get(device, 0) + 1

    def rename(self, device, name):
        with self._write_lock, closing(self._connect()) as c, c:
            return c.execute("UPDATE devices SET name=? WHERE id=?", (name, device)).rowcount > 0

    def purge_before(self, ts):
        with self._write_lock, closing(self._connect()) as c, c:
            n = c.execute("DELETE FROM records WHERE ts<?", (ts,)).rowcount
        with self._cache_lock:
            self._gen += 1
        return n

    def devices(self):
        cols = ",".join(METRICS)
        out = []
        with closing(self._connect()) as c:
            devs = c.execute("SELECT id,name,fw,first_seen,last_seen FROM devices ORDER BY id").fetchall()
            for dev_id, name, fw, first_seen, last_seen in devs:
                first = c.execute("SELECT min(ts) FROM records WHERE device=?", (dev_id,)).fetchone()[0]
                count = self._count(c, dev_id)
                row = c.execute("SELECT ts,dur,%s FROM records WHERE device=? ORDER BY ts DESC LIMIT 1" % cols,
                                (dev_id,)).fetchone()
                latest = None
                if row:
                    latest = {"ts": row[0], "dur": row[1]}
                    latest.update({m: _round(row[i + 2], m) for i, m in enumerate(METRICS)})
                out.append({"id": dev_id, "name": name, "fw": fw, "first_seen": first_seen, "last_seen": last_seen,
                            "first_ts": first, "count": count, "latest": latest})
        return out

    @staticmethod
    def _count(c, device):
        """记录条数。数一遍几百万条要好几秒，已经聚合过的格直接取现成的"""
        if c.execute("PRAGMA user_version").fetchone()[0] < SEEDED:
            return c.execute("SELECT count(*) FROM records WHERE device=?", (device,)).fetchone()[0]
        done = c.execute("SELECT coalesce(sum(n),0) FROM rollup r WHERE device=? AND NOT EXISTS "
                         "(SELECT 1 FROM dirty_slot d WHERE d.device=r.device AND d.slot=r.slot)", (device,)).fetchone()[0]
        rest = c.execute("SELECT count(*) FROM dirty_slot d CROSS JOIN records r ON r.device=d.device "
                         "AND r.ts>=d.slot*%d AND r.ts<d.slot*%d+%d WHERE d.device=?" % (SLOT_S, SLOT_S, SLOT_S),
                         (device,)).fetchone()[0]
        return done + rest

    def series(self, device, t0, t1, points, tz_s=0):
        """把 [t0, t1) 分成不多于 points 段，每段给出平均（按记录时长加权）、最低、最高。没有数据的段省略。
        段的边界按 tz_s 对齐到当地的整点、零点。"""
        raw = (t1 - t0) / float(points)
        with closing(self._reader()) as c:
            if raw < 3600:   # 段不能比记录本身还短：一分钟一条的旧数据按 20 s 分段，会变成一个个孤立的点
                raw = max(raw, c.execute("SELECT max(dur) FROM records WHERE device=? AND ts>=? AND ts<?",
                                         (device, t0, t1)).fetchone()[0] or 0)
            step = next((s for s in STEPS if s >= raw), int(math.ceil(raw / 86400.0)) * 86400)
            return self._series(c, device, t0, t1, step, tz_s)

    def _series(self, c, device, t0, t1, step, tz_s):
        if step % SLOT_S == 0 and tz_s % SLOT_S == 0:
            self._window(c, "w", device, t0, t1)
            cols = ",".join("%s,min(%s_lo),max(%s_hi),sum(%s_n)" % (_wavg(m), m, m, m) for m in METRICS)
            src, args = "temp.w", ()
            bucket = "(slot*%d+%d)/%d*%d-%d" % (SLOT_S, tz_s, step, step, tz_s)
        else:
            cols = ",".join("sum({m}*dur)*1.0/sum(({m} IS NOT NULL)*dur),min({m}),max({m}),count({m})".format(m=m)
                            for m in METRICS)
            src, args = "records WHERE device=? AND ts>=? AND ts<?", (device, t0, t1)
            bucket = "(ts+%d)/%d*%d-%d" % (tz_s, step, step, tz_s)
        rows = c.execute("SELECT %s AS b,%s FROM %s GROUP BY b ORDER BY b" % (bucket, cols, src), args).fetchall()
        total = c.execute("SELECT %s FROM %s" % (cols, src), args).fetchone()
        res = {"device": device, "from": t0, "to": t1, "step": step, "ts": [r[0] for r in rows],
               "avg": {}, "min": {}, "max": {}, "stats": {}}
        for i, m in enumerate(METRICS):
            res["avg"][m] = [_round(r[1 + 4 * i], m) for r in rows]
            res["min"][m] = [_round(r[2 + 4 * i], m) for r in rows]
            res["max"][m] = [_round(r[3 + 4 * i], m) for r in rows]
            a, lo, hi, n = total[4 * i:4 * i + 4]
            res["stats"][m] = {"avg": _round(a, m), "min": _round(lo, m), "max": _round(hi, m), "n": n or 0}
        return res

    # ── 汇总 ──
    def summary(self, device, t0, t1, tz_s, now):
        """[t0, t1) 内的汇总。tz_s 是浏览器所在时区相对 UTC 的秒数，按它切"日"和"时"。
        同一段时间、设备没有新数据时直接用缓存（网页每分钟刷新一次）。"""
        key = (device, t0, t1, tz_s)
        with self._cache_lock:
            ver = (self._gen, self._ver.get(device, 0))
            hit = self._cache.get(key)
            if hit and hit[0] == ver:
                self._cache.move_to_end(key)
                return hit[1]
        with closing(self._reader()) as c:
            res = self._summary(c, device, t0, t1, tz_s, now)
        with self._cache_lock:
            self._cache[key] = (ver, res)
            while len(self._cache) > SUMMARY_CACHE:
                self._cache.popitem(last=False)
        return res

    def _summary(self, c, device, t0, t1, tz_s, now):
        self._window(c, "w", device, t0, t1)
        cols = ["sum(n)", "sum(dur)"] + ["sum(o%d)" % k for k in range(5)]
        for m in METRICS:
            cols += [x.format(m=m) for x in ("sum({m}_n)", "sum({m}_w)", "sum({m}_s)", "sum({m}_q)", "min({m}_lo)",
                                             "max({m}_hi)", "sum({m}_l1)", "sum({m}_l2)", "sum({m}_l3)", "sum({m}_l4)")]
        row = c.execute("SELECT %s FROM temp.w" % ",".join(cols)).fetchone()
        mins = lambda s: _mins((s or 0) / 60.0)
        ends = [c.execute("SELECT %s(ts) FROM records WHERE device=? AND ts>=? AND ts<?" % f, (device, t0, t1)).fetchone()[0]
                for f in ("min", "max")]
        first_ever = c.execute("SELECT min(ts) FROM records WHERE device=?", (device,)).fetchone()[0]
        start = max(t0, first_ever or t0)
        end = min(t1, now // 60 * 60 + 60)
        res = {
            "device": device, "from": t0, "to": t1, "tz": tz_s // 60,
            "n": row[0] or 0, "covered": mins(row[1]), "expected": max(0, (end - start) // 60),
            "first": ends[0], "last": ends[1],
            "overall": {"levels": [mins(x) for x in row[2:7]]},
            "metrics": {}, "prev": None, "daily": [], "hours": {}, "profile": None, "heat": None, "corr": None,
            "episodes": [], "episodes_total": 0, "anomalies": [], "anomalies_total": 0, "ventilation": None,
        }

        bins = self._bins(c, device, t0, t1) if res["n"] else {}
        for i, m in enumerate(METRICS):
            n, w, s, q, lo, hi = row[7 + 10 * i:13 + 10 * i]
            levels = [mins(x) for x in row[13 + 10 * i:17 + 10 * i]]
            out = {"n": n or 0, "avg": None, "min": _round(lo, m), "max": _round(hi, m), "std": None,
                   "p5": None, "p25": None, "p50": None, "p75": None, "p95": None, "min_ts": None, "max_ts": None,
                   "levels": levels[:3] if m in BANDS else levels, "trend": None, "dist": None}
            res["metrics"][m] = out
            if not n:
                continue
            out["avg"] = _round(s / w, m)
            out["std"] = _round(math.sqrt(max(0.0, q / w - (s / w) ** 2)), m)
            for p in (5, 25, 50, 75, 95):
                out["p%d" % p] = _round(an.weighted_quantile(bins[m], p / 100.0), m)
            out["dist"] = an.distribution(bins[m], BIN_W[m])
            if out["dist"]:
                out["dist"]["w"] = [mins(x) for x in out["dist"]["w"]]
            for name, v, col in (("min_ts", lo, "lo"), ("max_ts", hi, "hi")):   # 第一次出现的时刻
                slot = c.execute("SELECT min(slot) FROM temp.w WHERE %s_%s=?" % (m, col), (v,)).fetchone()[0]
                out[name] = c.execute("SELECT min(ts) FROM records WHERE device=? AND ts>=? AND ts<? AND %s=?" % m,
                                      (device, max(t0, slot * SLOT_S), min(t1, (slot + 1) * SLOT_S), v)).fetchone()[0]
        if not res["n"]:
            return res

        self._prev(c, res, device, t0, t1)

        # 每日（按浏览器时区的零点切分）
        aggs = ",".join("%s,min(%s_lo),max(%s_hi)" % (_wavg(m), m, m) for m in METRICS)
        for r in c.execute("SELECT (slot*%d+%d)/86400 AS d,sum(n),sum(dur),%s FROM temp.w GROUP BY d ORDER BY d"
                           % (SLOT_S, tz_s, aggs)):
            day = {"start": r[0] * 86400 - tz_s, "n": r[1], "covered": mins(r[2]), "avg": {}, "min": {}, "max": {}}
            for i, m in enumerate(METRICS):
                day["avg"][m], day["min"][m], day["max"][m] = [_round(x, m) for x in r[3 + 3 * i:6 + 3 * i]]
            res["daily"].append(day)
        whole = [d for d in res["daily"] if d["covered"] >= TREND_MIN_COVER * 1440]
        for m in METRICS:
            tr = an.trend([(d["start"] // 86400, d["avg"][m]) for d in whole if d["avg"][m] is not None])
            if tr:
                res["metrics"][m]["trend"] = {"slope": round(tr["slope"], DECIMALS[m] + 3), "p": round(tr["p"], 4),
                                              "n": tr["n"]}

        # 一天里各个钟点的平均
        aggs = ",".join(_wavg(m) for m in METRICS)
        res["hours"] = {m: [None] * 24 for m in METRICS}
        for r in c.execute("SELECT ((slot*%d+%d)/3600)%%24 AS h,%s FROM temp.w GROUP BY h" % (SLOT_S, tz_s, aggs)):
            for i, m in enumerate(METRICS):
                res["hours"][m][r[0]] = _round(r[1 + i], m)

        # 逐小时平均：两个月以内给网页画热力图；日内规律和相关性也按它算
        hourly = c.execute("SELECT (slot*%d+%d)/3600 AS h,sum(dur),%s FROM temp.w GROUP BY h ORDER BY h"
                           % (SLOT_S, tz_s, aggs)).fetchall()
        if t1 - t0 <= HEAT_MAX_SPAN_S:
            res["heat"] = {"ts": [r[0] * 3600 - tz_s for r in hourly],
                           "avg": {m: [_round(r[2 + i], m) for r in hourly] for i, m in enumerate(METRICS)}}
        hourly = [r for r in hourly if r[1] >= 900]   # 只有零星几条记录的小时代表不了这一小时
        if len({r[0] // 24 for r in hourly}) >= 3:
            res["profile"] = {}
            for i, m in enumerate(METRICS):
                prof = an.day_profile([r[0] for r in hourly], [r[2 + i] for r in hourly])
                for part in prof.values():
                    for k in ("mid", "lo", "hi"):
                        part[k] = [_round(x, m) for x in part[k]]
                res["profile"][m] = prof
        res["corr"] = self._corr(res, hourly)

        eps = self._episodes(c, device, t0, t1)
        res["episodes_total"] = len(eps)
        eps.sort(key=lambda e: (e["end"] - e["start"], e["level"]), reverse=True)
        res["episodes"] = sorted(eps[:MAX_EPISODES], key=lambda e: e["start"], reverse=True)
        odd = self._anomalies(c, device, t0, t1, tz_s)
        res["anomalies_total"] = len(odd)
        odd.sort(key=lambda e: e["score"], reverse=True)
        res["anomalies"] = sorted(odd[:MAX_EPISODES], key=lambda e: e["start"], reverse=True)
        res["ventilation"] = self._ventilation(c, device, t0, t1)
        return res

    def _prev(self, c, res, device, t0, t1):
        """与往前推整天数的同一段时间对比。推整天而不是推时间段的长度：拿下午和上午比，看到的只是昼夜差别"""
        days = max(1, -(-(t1 - t0) // 86400))
        p0, p1 = t0 - days * 86400, t1 - days * 86400
        self._window(c, "p", device, p0, p1)
        row = c.execute("SELECT sum(dur),%s FROM temp.p" % ",".join(
            "%s,sum(%s_l3)+sum(%s_l4),sum(%s_w)" % (_wavg(m), m, m, m) for m in METRICS)).fetchone()
        if not row[0] or row[0] / 60.0 < PREV_MIN_COVER * res["covered"]:
            return
        res["prev"] = {"from": p0, "to": p1, "days": days, "covered": _mins(row[0] / 60.0), "metrics": {}}
        for i, m in enumerate(METRICS):
            avg, over, w = row[1 + 3 * i:4 + 3 * i]
            if w:
                res["prev"]["metrics"][m] = {"avg": _round(avg, m), "over": round(over * 100.0 / w, 2)}

    @staticmethod
    def _corr(res, hourly):
        """两两相关，用小时平均算（去掉分钟级的噪声）：皮尔逊看直线关系，斯皮尔曼看名次、不怕尖峰，
        再看错开几小时后是否更强"""
        keys = [m for m in CORR_METRICS if res["metrics"][m]["n"]]
        if len(keys) < 2 or len(hourly) < 6:   # 小时数太少时系数没有意义
            return None
        col = {m: [r[2 + METRICS.index(m)] for r in hourly] for m in keys}
        # 错开比较要求等间隔：缺的小时补成 None
        last = hourly[-1][0]
        base = max(hourly[0][0], last - LAG_HOURS + 1)
        grid = {m: [None] * (last - base + 1) for m in keys}
        for r in hourly:
            if r[0] >= base:
                for m in keys:
                    grid[m][r[0] - base] = r[2 + METRICS.index(m)]
        rd = lambda r: None if r is None else round(r, 3)
        size = range(len(keys))
        out = {"keys": keys, "r": [[1.0 if i == j else None for j in size] for i in size],
               "rs": [[1.0 if i == j else None for j in size] for i in size], "lag": [[None] * len(keys) for _ in size]}
        for i in size:
            for j in range(i + 1, len(keys)):
                xs, ys = an.paired(col[keys[i]], col[keys[j]])
                if len(xs) < 6:
                    continue
                r = an.pearson(xs, ys)
                out["r"][i][j] = out["r"][j][i] = rd(r)
                out["rs"][i][j] = out["rs"][j][i] = rd(an.spearman(xs, ys))
                lag = an.best_lag(grid[keys[i]], grid[keys[j]], r)
                if lag:   # 正数：列 j 比行 i 晚这么多小时
                    out["lag"][i][j] = [lag[0], rd(lag[1])]
                    out["lag"][j][i] = [-lag[0], rd(lag[1])]
        return out

    @staticmethod
    def _episodes(c, device, t0, t1):
        """超标时段：达到"较差"开始，回落到阈值的 EPISODE_HOLD 以下、或断开超过 EPISODE_GAP_S 结束。
        起止都落在真正超标的记录上，minutes 只累计超标的部分。最高值没碰到线的格不用读原始记录。"""
        eps = []
        for m in EPISODE_METRICS:
            limit = THRESH[m][1]
            hold = limit * EPISODE_HOLD
            if not c.execute("SELECT 1 FROM temp.w WHERE %s_hi>=? LIMIT 1" % m, (limit,)).fetchone():
                continue
            cur, seen = None, 0
            for ts, d, v in c.execute(
                    "SELECT r.ts,r.dur,r.{m} FROM (SELECT DISTINCT slot FROM temp.w WHERE {m}_hi>=? ORDER BY slot) w "
                    "CROSS JOIN records r ON r.device=? AND r.ts>=max(w.slot*{s},?) AND r.ts<min(w.slot*{s}+{s},?) "
                    "WHERE r.{m}>=? ORDER BY r.ts".format(m=m, s=SLOT_S),
                    (hold, device, t0, t1, hold)):
                if cur and (ts - seen > EPISODE_GAP_S - 60 or ts - cur["end"] > EPISODE_HOLD_S):
                    cur = None
                seen = ts + d
                if v < limit:
                    continue
                if cur:
                    cur["end"] = ts + d
                    cur["minutes"] += d / 60.0
                    if v > cur["peak"]:
                        cur["peak"], cur["peak_ts"] = v, ts
                else:
                    cur = {"metric": m, "start": ts, "end": ts + d, "minutes": d / 60.0, "peak": v, "peak_ts": ts}
                    eps.append(cur)
        for e in eps:
            e["level"] = level_of(e["metric"], e["peak"])
            e["peak"] = _round(e["peak"], e["metric"])
            e["minutes"] = _mins(e["minutes"])
        return eps

    def _anomalies(self, c, device, t0, t1, tz_s):
        """反常时段：与前后几周同一时刻相比明显偏高或偏低，不管有没有超标"""
        keys = [m for m in METRICS if m in ANOMALY_FLOOR]
        a, off = -(-t0 // SLOT_S), tz_s // SLOT_S
        self._rebuild(c, device, (a - BASE_DAYS * 96, a), (0, 0))
        sel = "SELECT slot,%s FROM %%s" % ",".join("%s_s/%s_w" % (m, m) for m in keys)
        rows = c.execute(sel % "rollup WHERE device=? AND slot>=? AND slot<? ORDER BY slot",
                         (device, a - BASE_DAYS * 96, t0 // SLOT_S)).fetchall()
        rows += c.execute(sel % "temp.w WHERE dur>=300 ORDER BY slot").fetchall()
        slots, out = [r[0] + off for r in rows], []
        for i, m in enumerate(keys):
            for e in an.anomalies(slots, [r[1 + i] for r in rows], ANOMALY_FLOOR[m], 96, t0 // SLOT_S + off):
                at = lambda s: (s - off) * SLOT_S
                out.append({"metric": m, "start": max(t0, at(e["first"])), "end": min(t1, at(e["last"] + 1)),
                            "peak": _round(e["peak"], m), "peak_ts": at(e["peak_slot"]), "usual": _round(e["usual"], m),
                            "dir": e["dir"], "score": round(e["score"], 1), "level": level_of(m, e["peak"])})
        return out

    @staticmethod
    def _ventilation(c, device, t0, t1):
        """换气次数估算，见 airmon_analysis.air_changes"""
        pts = c.execute("SELECT ts/{0}*{0} AS b,sum(co2*dur)*1.0/sum(dur) FROM records WHERE device=? AND ts>=? AND ts<? "
                        "AND co2 IS NOT NULL GROUP BY b ORDER BY b".format(VENT_STEP_S),
                        (device, max(t0, t1 - VENT_MAX_SPAN_S), t1)).fetchall()
        items = an.air_changes(pts, VENT_STEP_S)
        if not items:
            return None
        rates = [(x["ach"], x["end"] - x["start"]) for x in items]
        return {"median": round(an.weighted_quantile(sorted(rates), 0.5), 2), "total": len(items),
                "items": [{"start": x["start"], "end": x["end"], "from": round(x["from"]), "to": round(x["to"]),
                           "ach": round(x["ach"], 2), "r2": round(x["r2"], 2)} for x in items[::-1][:MAX_EPISODES]]}

    def export_rows(self, device, t0, t1):
        with closing(self._connect()) as c:
            cur = c.execute("SELECT ts,%s FROM records WHERE device=? AND ts>=? AND ts<? ORDER BY ts"
                            % ",".join(METRICS), (device, t0, t1))
            for row in cur:
                yield row

    def export_avg(self, device, t0, t1, step, tz_s):
        """每小时 / 每日平均，段的边界按当地时间"""
        with closing(self._reader()) as c:
            s = self._series(c, device, t0, t1, step, tz_s)
        for i, ts in enumerate(s["ts"]):
            yield (ts,) + tuple(s["avg"][m][i] for m in METRICS)


def csv_line(row):
    ts = row[0]
    cells = [str(ts), time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(ts))]
    for i, m in enumerate(METRICS):
        v = row[i + 1]
        cells.append("" if v is None else "%.*f" % (DECIMALS[m], v))
    return ",".join(cells) + "\n"


CSV_HEADER = "ts,utc," + ",".join(METRICS) + "\n"  # 与设备存储卡上的 CSV 相同


class Updater:
    """网页上的“更新”按钮。这里只查有没有新版本、写请求文件，真正的更新由 root 的 airmon_update.py 做。"""
    CHECK_S = 3600       # 查到的结果用这么久
    RECHECK_S = 90       # 手动检查、上次没查成时，至少隔这么久（GitHub 对未登录的查询限每小时 60 次）
    PICKUP_S = 30        # 请求文件这么久还没人处理，说明 airmon-update.path 没在运行
    RUN_S = 400          # 比 airmon-update.service 的超时略长

    def __init__(self, repo, request, state=airmon_update.STATE, fetch=airmon_update.latest_release):
        self.repo = repo
        self.request = Path(request)
        self.state = Path(state)
        self.fetch = fetch
        self._lock = threading.Lock()
        self._at = None      # 上次查询的时刻（monotonic）
        self._ok = False
        self._latest = None

    def _check(self, force):
        with self._lock:
            age = None if self._at is None else time.monotonic() - self._at
            if age is None or age >= (self.RECHECK_S if force or not self._ok else self.CHECK_S):
                try:
                    rel = self.fetch(self.repo)
                    self._latest = rel["version"] if rel else None
                    self._ok = True
                except Exception as e:
                    log.warning("检查更新失败：%s", e)
                    self._ok = False
                self._at = time.monotonic()
            new = self._latest
            if new and airmon_update.version_key(new) <= airmon_update.version_key(VERSION):
                new = None
            return self._ok, new

    def _progress(self):
        """(状态, 版本, 错误)：状态为 running / failed / 空"""
        now = time.time()
        try:
            if now - self.request.stat().st_mtime < self.PICKUP_S:
                return "running", "", ""
            return "failed", "", "更新服务没有运行"
        except OSError:
            pass
        try:
            s = json.loads(self.state.read_text(encoding="utf-8"))
            state, version, error, at = s["state"], s["version"], s["error"], s["at"]
        except (OSError, ValueError, KeyError, TypeError):
            return "", "", ""
        if state == "running" and now - at > self.RUN_S:
            return "failed", version, "更新中断"
        return (state if state in ("running", "failed") else ""), version, error

    def status(self, force=False):
        state, version, error = self._progress()
        if state == "running":
            return {"checked": True, "latest": version or self._latest, "state": state, "error": ""}
        ok, new = self._check(force)
        if state == "failed" and (not new or version not in ("", new)):  # 已经是新版，或又出了更新的版本
            state, error = "", ""
        return {"checked": ok, "latest": new, "state": state, "error": error}

    def start(self):
        if self._progress()[0] == "running":
            return
        tmp = self.request.with_suffix(".tmp")   # 先写好再改名，时刻才是新的
        tmp.write_bytes(b"")
        tmp.replace(self.request)


# ── HTTP ─────────────────────────────────────────────────

class Handler(BaseHTTPRequestHandler):
    server_version = "airmon/" + VERSION

    @property
    def app(self):
        return self.server.app

    def log_message(self, fmt, *args):
        log.debug("%s %s", self._ip(), fmt % args)

    def _ip(self):
        if self.app.trust_proxy:
            fwd = self.headers.get("X-Forwarded-For", "")
            if fwd:
                return fwd.split(",")[0].strip()[:64]
        return self.client_address[0]

    # 响应
    def _headers(self, status, ctype, length=None, extra=None):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        if length is not None:
            self.send_header("Content-Length", str(length))
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()

    def send_json(self, status, obj):
        body = json.dumps(obj, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8")
        self._headers(status, "application/json; charset=utf-8", len(body), {"Cache-Control": "no-store"})
        if self.command != "HEAD":
            self.wfile.write(body)

    def send_static(self, path):
        name, ctype = STATIC[path]
        try:
            body = (WEB_DIR / name).read_bytes()
        except OSError:
            raise HttpError(404, "缺少网页文件 %s" % name)
        self._headers(200, ctype, len(body), {"Cache-Control": "no-cache", "Content-Security-Policy": CSP})
        if self.command != "HEAD":
            self.wfile.write(body)

    # 鉴权
    def _view_allowed(self):
        pw = self.app.view_password
        if not pw:
            return True
        auth = self.headers.get("Authorization", "")
        if auth.startswith("Basic "):
            try:
                given = base64.b64decode(auth[6:], validate=True).decode("utf-8").partition(":")[2]
            except (ValueError, UnicodeDecodeError):
                given = ""
            if hmac.compare_digest(given.encode("utf-8"), pw.encode("utf-8")):
                return True
        self._headers(401, "text/plain; charset=utf-8", 0, {"WWW-Authenticate": 'Basic realm="airmon", charset="UTF-8"'})
        return False

    def _ingest_allowed(self):
        if not self.app.tokens:
            return True
        auth = self.headers.get("Authorization", "")
        given = auth[7:].strip().encode("utf-8") if auth.startswith("Bearer ") else b""
        ok = False
        for t in self.app.tokens:  # 逐个比较完，不提前退出
            ok |= hmac.compare_digest(given, t.encode("utf-8"))
        return ok

    def _body(self):
        n = self.headers.get("Content-Length")
        if n is None:
            raise HttpError(411, "需要 Content-Length")
        try:
            n = int(n)
        except ValueError:
            raise HttpError(400, "Content-Length 无效")
        if n < 0 or n > MAX_BODY:
            raise HttpError(413, "请求体过大")
        return self.rfile.read(n)

    # 参数
    @staticmethod
    def _qint(q, key, default=None, lo=None, hi=None):
        v = q.get(key, [None])[0]
        if v is None or v == "":
            if default is None:
                raise HttpError(400, "缺少参数 %s" % key)
            return default
        try:
            v = int(float(v))
        except ValueError:
            raise HttpError(400, "参数 %s 无效" % key)
        if lo is not None:
            v = max(lo, v)
        if hi is not None:
            v = min(hi, v)
        return v

    def _tz(self, q):
        """tz 参数换成秒，取整到 15 分钟（现行时区都是它的整数倍）"""
        return round(self._qint(q, "tz", 0, -TZ_MAX_MIN, TZ_MAX_MIN) / 15) * SLOT_S

    def _range(self, q):
        dev = q.get("device", [""])[0]
        if not DEVICE_RE.fullmatch(dev):
            raise HttpError(400, "参数 device 无效")
        now = int(time.time())
        t1 = self._qint(q, "to", now + 60)
        t0 = self._qint(q, "from", t1 - 86400)
        if t1 <= t0:
            raise HttpError(400, "from 应早于 to")
        if t1 - t0 > MAX_SPAN_S:
            raise HttpError(400, "时间段过长")
        return dev, t0, t1

    def _dispatch(self, fn):
        try:
            fn()
        except HttpError as e:
            self.send_json(e.status, {"error": e.message})
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception:
            log.exception("处理 %s %s 出错", self.command, self.path)
            try:
                self.send_json(500, {"error": "服务器内部错误"})
            except OSError:
                pass

    # 路由
    def do_GET(self):
        self._dispatch(self._get)

    def do_HEAD(self):
        self._dispatch(self._get)

    def do_POST(self):
        self._dispatch(self._post)

    def _get(self):
        url = urlsplit(self.path)
        path, q = url.path, parse_qs(url.query)
        if path == "/healthz":
            return self.send_json(200, {"ok": True, "version": VERSION})
        if not self._view_allowed():
            return
        if path in STATIC:
            return self.send_static(path)
        if path == "/api/v1/devices":
            return self.send_json(200, {"now": int(time.time()), "devices": self.app.store.devices()})
        if path == "/api/v1/series":
            dev, t0, t1 = self._range(q)
            points = self._qint(q, "points", 400, 1, MAX_POINTS)
            return self.send_json(200, self.app.store.series(dev, t0, t1, points, self._tz(q)))
        if path == "/api/v1/summary":
            dev, t0, t1 = self._range(q)
            return self.send_json(200, self.app.store.summary(dev, t0, t1, self._tz(q), int(time.time())))
        if path == "/api/v1/export.csv":
            step = self._qint(q, "step", 0)
            if step not in (0, 3600, 86400):
                raise HttpError(400, "step 应为 3600 或 86400")
            return self._export(*self._range(q), step=step, tz_s=self._tz(q))
        if path == "/api/v1/update":
            return self.send_json(200, self._update_status(q.get("check", ["0"])[0] == "1"))
        raise HttpError(404, "没有这个地址")

    def _update_status(self, force=False):
        up = self.app.updater
        if up is None:
            return {"version": VERSION, "enabled": False}
        return dict(up.status(force), version=VERSION, enabled=True, token=not self.app.view_password)

    def _export(self, dev, t0, t1, step=0, tz_s=0):
        day = lambda t: time.strftime("%Y%m%d", time.localtime(t))
        fname = "%s_%s-%s%s.csv" % (dev, day(t0), day(t1 - 1), {0: "", 3600: "_hourly", 86400: "_daily"}[step])
        # HTTP/1.0：不给长度，写完关闭连接，大文件也不必整个放进内存
        self._headers(200, "text/csv; charset=utf-8", None,
                      {"Content-Disposition": 'attachment; filename="%s"' % fname, "Cache-Control": "no-store"})
        if self.command == "HEAD":
            return
        buf = [CSV_HEADER]
        store = self.app.store
        for row in store.export_avg(dev, t0, t1, step, tz_s) if step else store.export_rows(dev, t0, t1):
            buf.append(csv_line(row))
            if len(buf) >= 1000:
                self.wfile.write("".join(buf).encode("ascii"))
                buf.clear()
        self.wfile.write("".join(buf).encode("ascii"))

    def _post(self):
        path = urlsplit(self.path).path
        if path == "/api/v1/ingest":
            return self._ingest()
        if path == "/api/v1/update":
            return self._start_update()
        m = re.fullmatch(r"/api/v1/devices/([^/]+)", path)
        if m:
            if not self._view_allowed():
                return
            dev = unquote(m.group(1))
            try:
                doc = json.loads(self._body().decode("utf-8"))
                name = doc["name"]
                if not isinstance(name, str):
                    raise TypeError
            except (ValueError, UnicodeDecodeError, KeyError, TypeError):
                raise HttpError(400, '应为 {"name": "..."}')
            name = " ".join(name.split())[:NAME_MAX]
            if not self.app.store.rename(dev, name):
                raise HttpError(404, "没有这个设备")
            return self.send_json(200, {"id": dev, "name": name})
        raise HttpError(404, "没有这个地址")

    def _start_update(self):
        self._body()
        if self.app.view_password:
            if not self._view_allowed():
                return
        elif not self.app.tokens or not self._ingest_allowed():
            raise HttpError(401, "令牌无效")
        # 浏览器会自动带上网页密码；别的网站不能跨站发 JSON 请求，借此挡住伪造的点击
        if not self.headers.get("Content-Type", "").startswith("application/json"):
            raise HttpError(415, "应为 application/json")
        if self.app.updater is None:
            raise HttpError(404, "这台服务器没有启用网页更新")
        log.info("网页请求更新（来自 %s）", self._ip())
        self.app.updater.start()
        self.send_json(202, self._update_status())

    def _ingest(self):
        body = self._body()
        if not self._ingest_allowed():
            log.warning("拒绝上传：令牌不对（来自 %s）", self._ip())
            raise HttpError(401, "令牌无效")
        now = int(time.time())
        device, fw, rows, skipped = parse_upload(body, now)
        if rows:
            self.app.store.ingest(device, fw, rows, self._ip(), now)
        log.info("%s 上传 %d 条%s", device, len(rows), "，跳过 %d 条" % skipped if skipped else "")
        self.send_json(200, {"accepted": len(rows), "skipped": skipped})


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def make_server(app, host, port):
    srv = Server((host, port), Handler)
    srv.app = app
    return srv


def make_app(db, tokens=(), view_password="", trust_proxy=False, updater=None):
    return SimpleNamespace(store=Store(db), tokens=[t for t in tokens if t], view_password=view_password or "",
                           trust_proxy=trust_proxy, updater=updater)


def _retention_loop(store, keep_days):
    while True:
        try:
            n = store.purge_before(int(time.time()) - keep_days * 86400)
            if n:
                log.info("删除了 %d 条超过 %d 天的记录", n, keep_days)
                store.warm()
        except sqlite3.Error:
            log.exception("清理旧记录失败")
        time.sleep(3600)


def _warm(store):
    t = time.monotonic()
    try:
        store.warm()
        log.info("历史数据的预聚合已就绪（%.1f 秒）", time.monotonic() - t)
    except sqlite3.Error:
        log.exception("预聚合失败，用到时会再算")


def main(argv=None):
    env = os.environ.get
    ap = argparse.ArgumentParser(description="室内空气监测仪数据服务器")
    ap.add_argument("--host", default=env("AIRMON_HOST", "0.0.0.0"), help="监听地址（默认 0.0.0.0）")
    ap.add_argument("--port", type=int, default=int(env("AIRMON_PORT", "8080")), help="端口（默认 8080）")
    ap.add_argument("--db", default=env("AIRMON_DB", "airmon.db"), help="SQLite 数据库文件（默认 ./airmon.db）")
    ap.add_argument("--token", action="append", default=[],
                    help="设备上传令牌，可写多次；也可用环境变量 AIRMON_TOKENS（逗号分隔）")
    ap.add_argument("--view-password", default=env("AIRMON_VIEW_PASSWORD", ""),
                    help="查看网页的密码（HTTP 基本认证，用户名随意）；不设则网页公开")
    ap.add_argument("--keep-days", type=int, default=int(env("AIRMON_KEEP_DAYS", "0")),
                    help="只保留最近多少天的记录，0 = 永久保留（默认）")
    ap.add_argument("--trust-proxy", action="store_true", help="在反向代理后面运行时，按 X-Forwarded-For 记录设备地址")
    ap.add_argument("-v", "--verbose", action="store_true", help="记录每个请求")
    a = ap.parse_args(argv)

    logging.basicConfig(level=logging.DEBUG if a.verbose else logging.INFO,
                        format="%(asctime)s %(levelname)s %(message)s", datefmt="%Y-%m-%d %H:%M:%S")
    tokens = a.token + [t.strip() for t in env("AIRMON_TOKENS", "").split(",") if t.strip()]
    # 请求文件的位置由 airmon.service 给出；直接用命令行运行时没有，也就不查更新
    request, repo = env("AIRMON_UPDATE_REQUEST", ""), env("AIRMON_UPDATE_REPO", airmon_update.DEFAULT_REPO)
    app = make_app(a.db, tokens, a.view_password, a.trust_proxy, Updater(repo, request) if request and repo else None)
    if not tokens:
        log.warning("没有设置上传令牌：任何人都能往这台服务器写数据。公网部署请加 --token")
    if a.keep_days > 0:
        threading.Thread(target=_retention_loop, args=(app.store, a.keep_days), daemon=True).start()

    srv = make_server(app, a.host, a.port)
    threading.Thread(target=_warm, args=(app.store,), daemon=True).start()
    log.info("airmon %s 已启动：http://%s:%d/  数据库 %s", VERSION, a.host, a.port, os.path.abspath(a.db))
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
