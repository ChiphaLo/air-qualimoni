#!/usr/bin/env python3
"""室内空气监测仪数据服务器。

接收设备上传的均值记录（协议见 firmware/components/am_core/include/am_upload.h），存进 SQLite，
并提供查看数据的网页和 JSON 接口。只用 Python 标准库（3.8 及以上），没有第三方依赖。

    python airmon_server.py --token <上传令牌>
    然后用浏览器打开 http://<服务器地址>:8080/

接口：
    POST /api/v1/ingest            设备上传（Bearer 令牌）
    GET  /api/v1/devices           设备列表与各自最新一条记录
    GET  /api/v1/series            按时间段聚合的曲线：device, from, to（Unix 秒）, points
    GET  /api/v1/summary           时间段汇总：各项统计与分级占比、每日、每小时、相关性、超标时段；device, from, to, tz
    GET  /api/v1/export.csv        导出原始记录：device, from, to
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
MAX_EPISODES = 20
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


def _pearson(n, sx, sy, sxy, sxx, syy):
    if not n or n < 3:
        return None
    vx, vy = n * sxx - sx * sx, n * syy - sy * sy
    if vx <= 1e-12 * n * n or vy <= 1e-12 * n * n:  # 有一项几乎是常数，相关系数没有意义
        return None
    r = (n * sxy - sx * sy) / math.sqrt(vx * vy)
    return round(max(-1.0, min(1.0, r)), 3)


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
            # 旧库没有 dur 列：补上，已有的记录都是一分钟一条
            if "dur" not in [r[1] for r in c.execute("PRAGMA table_info(records)")]:
                c.execute("ALTER TABLE records ADD COLUMN dur INTEGER NOT NULL DEFAULT %d" % DEFAULT_PERIOD_S)
                c.commit()

    def _connect(self):
        c = sqlite3.connect(self.path, timeout=15)
        c.execute("PRAGMA synchronous=NORMAL")
        return c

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
                first, count = c.execute("SELECT min(ts),count(*) FROM records WHERE device=?", (dev_id,)).fetchone()
                row = c.execute("SELECT ts,dur,%s FROM records WHERE device=? ORDER BY ts DESC LIMIT 1" % cols,
                                (dev_id,)).fetchone()
                latest = None
                if row:
                    latest = {"ts": row[0], "dur": row[1]}
                    latest.update({m: _round(row[i + 2], m) for i, m in enumerate(METRICS)})
                out.append({"id": dev_id, "name": name, "fw": fw, "first_seen": first_seen, "last_seen": last_seen,
                            "first_ts": first, "count": count, "latest": latest})
        return out

    def series(self, device, t0, t1, points):
        """把 [t0, t1) 分成不多于 points 段，每段给出平均、最低、最高。没有数据的段省略。"""
        raw = (t1 - t0) / float(points)
        step = next((s for s in STEPS if s >= raw), int(math.ceil(raw / 86400.0)) * 86400)
        agg = ",".join("avg(%s),min(%s),max(%s)" % (m, m, m) for m in METRICS)
        tot = ",".join("avg(%s),min(%s),max(%s),count(%s)" % (m, m, m, m) for m in METRICS)
        with closing(self._connect()) as c:
            rows = c.execute(
                "SELECT ts/%d*%d AS b,%s FROM records WHERE device=? AND ts>=? AND ts<? GROUP BY b ORDER BY b"
                % (step, step, agg), (device, t0, t1)).fetchall()
            total = c.execute("SELECT %s FROM records WHERE device=? AND ts>=? AND ts<?" % tot,
                              (device, t0, t1)).fetchone()
        res = {"device": device, "from": t0, "to": t1, "step": step, "ts": [r[0] for r in rows],
               "avg": {}, "min": {}, "max": {}, "stats": {}}
        for i, m in enumerate(METRICS):
            res["avg"][m] = [_round(r[1 + 3 * i], m) for r in rows]
            res["min"][m] = [_round(r[2 + 3 * i], m) for r in rows]
            res["max"][m] = [_round(r[3 + 3 * i], m) for r in rows]
            a, lo, hi, n = total[4 * i:4 * i + 4]
            res["stats"][m] = {"avg": _round(a, m), "min": _round(lo, m), "max": _round(hi, m), "n": n}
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
        with closing(self._connect()) as c:
            res = self._summary(c, device, t0, t1, tz_s, now)
        with self._cache_lock:
            self._cache[key] = (ver, res)
            while len(self._cache) > SUMMARY_CACHE:
                self._cache.popitem(last=False)
        return res

    def _summary(self, c, device, t0, t1, tz_s, now):
        rng = "device=? AND ts>=? AND ts<?"
        args = (device, t0, t1)

        # 一遍扫描：各项的条数、平均、最低、最高、平方均值、各级分钟数，以及综合分级。
        # 分钟数按每条记录的时长（dur）累加，一分钟一条和 20 s 一条的数据混在一起也对
        inner = "ts,dur,%s,%s" % (",".join(METRICS), ",".join("%s AS l_%s" % (_level_sql(m), m) for m in METRICS))
        worst = "max(%s)" % ",".join("l_" + m for m in OVERALL)
        aggs = []
        for m in METRICS:
            aggs += ["count(%s)" % m, "avg(%s)" % m, "min(%s)" % m, "max(%s)" % m, "avg(%s*%s)" % (m, m)]
            aggs += ["sum((l_%s=%d)*dur)/60.0" % (m, k) for k in range(1, 5)]
        aggs += ["count(*)", "min(ts)", "max(ts)", "sum(dur)/60.0"] + ["sum((%s=%d)*dur)/60.0" % (worst, k)
                                                                       for k in range(5)]
        row = c.execute("SELECT %s FROM (SELECT %s FROM records WHERE %s)" % (",".join(aggs), inner, rng),
                        args).fetchone()
        nm = 9
        tail = row[nm * len(METRICS):]
        total, first, last = tail[0], tail[1], tail[2]
        first_ever = c.execute("SELECT min(ts) FROM records WHERE device=?", (device,)).fetchone()[0]
        start = max(t0, first_ever or t0)
        end = min(t1, now // 60 * 60 + 60)
        res = {
            "device": device, "from": t0, "to": t1, "tz": tz_s // 60,
            "n": total, "covered": _mins(tail[3]), "expected": max(0, (end - start) // 60),
            "first": first, "last": last,
            "overall": {"levels": [_mins(x) for x in tail[4:9]]},
            "metrics": {}, "daily": [], "hours": {}, "heat": None, "corr": None, "episodes": [],
        }

        means = {}
        for i, m in enumerate(METRICS):
            n, avg, lo, hi, sq = row[nm * i:nm * i + 5]
            levels = [_mins(x) for x in row[nm * i + 5:nm * i + 9]]
            if m in BANDS:
                levels = levels[:3]
            s = {"n": n, "avg": _round(avg, m), "min": _round(lo, m), "max": _round(hi, m),
                 "std": None, "p50": None, "p95": None, "min_ts": None, "max_ts": None, "levels": levels}
            if n:
                means[m] = avg
                s["std"] = _round(math.sqrt(max(0.0, sq - avg * avg)), m)
                # 分位数在 Python 里排序求（SQLite 的 ORDER BY … OFFSET 在几十万条上要好几秒）
                rows = c.execute("SELECT %s,ts FROM records WHERE %s AND %s IS NOT NULL" % (m, rng, m), args).fetchall()
                vals = [r[0] for r in rows]
                s["min_ts"] = rows[vals.index(min(vals))][1]  # 第一次出现的时刻
                s["max_ts"] = rows[vals.index(max(vals))][1]
                del rows
                vals.sort()
                for p in (50, 95):
                    s["p%d" % p] = _round(vals[max(0, -(-len(vals) * p // 100) - 1)], m)  # 最近秩法
                del vals
            res["metrics"][m] = s
        if not total:
            return res

        # 每日（按浏览器时区的零点切分）
        d_aggs = ",".join("avg(%s),min(%s),max(%s)" % (m, m, m) for m in METRICS)
        for r in c.execute("SELECT (ts+?)/86400 AS d,count(*),%s FROM records WHERE %s GROUP BY d ORDER BY d"
                           % (d_aggs, rng), (tz_s,) + args):
            day = {"start": r[0] * 86400 - tz_s, "n": r[1], "avg": {}, "min": {}, "max": {}}
            for i, m in enumerate(METRICS):
                day["avg"][m] = _round(r[2 + 3 * i], m)
                day["min"][m] = _round(r[3 + 3 * i], m)
                day["max"][m] = _round(r[4 + 3 * i], m)
            res["daily"].append(day)

        # 一天里各个钟点的平均
        h_aggs = ",".join("avg(%s)" % m for m in METRICS)
        hours = {m: [None] * 24 for m in METRICS}
        for r in c.execute("SELECT ((ts+?)/3600)%%24 AS h,%s FROM records WHERE %s GROUP BY h" % (h_aggs, rng),
                           (tz_s,) + args):
            for i, m in enumerate(METRICS):
                hours[m][r[0]] = _round(r[1 + i], m)
        res["hours"] = hours

        # 逐小时平均：两个月以内给网页画 日 × 时 热力图；相关性也按它算
        hourly = c.execute("SELECT (ts+?)/3600 AS h,%s FROM records WHERE %s GROUP BY h ORDER BY h"
                           % (h_aggs, rng), (tz_s,) + args).fetchall()
        if t1 - t0 <= HEAT_MAX_SPAN_S:
            res["heat"] = {"ts": [r[0] * 3600 - tz_s for r in hourly],
                           "avg": {m: [_round(r[1 + i], m) for r in hourly] for i, m in enumerate(METRICS)}}

        # 两两相关：皮尔逊系数，用小时平均算（去掉分钟级的噪声，也快得多）。先减去均值，数值更稳
        keys = [m for m in CORR_METRICS if m in means]
        col = {m: METRICS.index(m) + 1 for m in keys}
        mat = [[1.0 if a == b else None for b in keys] for a in keys]
        for i, a in enumerate(keys):
            for j in range(i + 1, len(keys)):
                b = keys[j]
                n = sx = sy = sxy = sxx = syy = 0.0
                for r in hourly:
                    x, y = r[col[a]], r[col[b]]
                    if x is None or y is None:
                        continue
                    x -= means[a]
                    y -= means[b]
                    n += 1
                    sx += x
                    sy += y
                    sxy += x * y
                    sxx += x * x
                    syy += y * y
                mat[i][j] = mat[j][i] = _pearson(n, sx, sy, sxy, sxx, syy)
        if len(keys) > 1 and len(hourly) >= 6:  # 小时数太少时系数没有意义
            res["corr"] = {"keys": keys, "r": mat}

        # 超标时段：连续处于"较差"及以上（记录间隔不超过 EPISODE_GAP_S）
        eps = []
        for m in EPISODE_METRICS:
            cur = None
            for ts, d, v in c.execute("SELECT ts,dur,%s FROM records WHERE %s AND %s>=? ORDER BY ts" % (m, rng, m),
                                      args + (THRESH[m][1],)):
                if cur and ts - cur["end"] <= EPISODE_GAP_S - 60:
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
        res["episodes_total"] = len(eps)
        eps.sort(key=lambda e: (e["end"] - e["start"], e["level"]), reverse=True)
        res["episodes"] = sorted(eps[:MAX_EPISODES], key=lambda e: e["start"], reverse=True)
        return res

    def export_rows(self, device, t0, t1):
        with closing(self._connect()) as c:
            cur = c.execute("SELECT ts,%s FROM records WHERE device=? AND ts>=? AND ts<? ORDER BY ts"
                            % ",".join(METRICS), (device, t0, t1))
            for row in cur:
                yield row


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
            return self.send_json(200, self.app.store.series(dev, t0, t1, points))
        if path == "/api/v1/summary":
            dev, t0, t1 = self._range(q)
            tz = self._qint(q, "tz", 0, -TZ_MAX_MIN, TZ_MAX_MIN)
            return self.send_json(200, self.app.store.summary(dev, t0, t1, tz * 60, int(time.time())))
        if path == "/api/v1/export.csv":
            return self._export(*self._range(q))
        if path == "/api/v1/update":
            return self.send_json(200, self._update_status(q.get("check", ["0"])[0] == "1"))
        raise HttpError(404, "没有这个地址")

    def _update_status(self, force=False):
        up = self.app.updater
        if up is None:
            return {"version": VERSION, "enabled": False}
        return dict(up.status(force), version=VERSION, enabled=True, token=not self.app.view_password)

    def _export(self, dev, t0, t1):
        day = lambda t: time.strftime("%Y%m%d", time.localtime(t))
        fname = "%s_%s-%s.csv" % (dev, day(t0), day(t1 - 1))
        # HTTP/1.0：不给长度，写完关闭连接，大文件也不必整个放进内存
        self._headers(200, "text/csv; charset=utf-8", None,
                      {"Content-Disposition": 'attachment; filename="%s"' % fname, "Cache-Control": "no-store"})
        if self.command == "HEAD":
            return
        buf = [CSV_HEADER]
        for row in self.app.store.export_rows(dev, t0, t1):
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
        except sqlite3.Error:
            log.exception("清理旧记录失败")
        time.sleep(3600)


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
