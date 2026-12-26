"""统计方法与预聚合的测试：答案已知的数据，以及和逐条直接计算的结果对照"""
import math
import os
import random
import sqlite3
import sys
import tempfile
import threading
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import airmon_analysis as an  # noqa: E402
import airmon_server as srv  # noqa: E402

DAY = 86400
T0 = 1767225600 // DAY * DAY   # 2026-01-01 UTC 零点（星期四）


class TestMethods(unittest.TestCase):
    def test_quantile_weights(self):
        self.assertEqual(an.weighted_quantile([(1, 20), (2, 20), (3, 60)], 0.5), 3)
        self.assertEqual(an.weighted_quantile([(1, 50), (2, 50)], 0.5), 1)
        self.assertIsNone(an.weighted_quantile([], 0.5))

    def test_distribution_keeps_total(self):
        bins = [(x / 10, 60) for x in range(100, 200)] + [(900.0, 20)]   # 一个尖峰
        d = an.distribution(bins, 0.1)
        self.assertEqual(sum(d["w"]), 100 * 60 + 20)
        self.assertLess(d["lo"] + d["step"] * len(d["w"]), 25)           # 没有被尖峰拉宽
        self.assertEqual(an.distribution([(5.0, 60)], 0.1)["w"], [60])

    def test_correlations(self):
        xs = [float(i) for i in range(20)]
        self.assertAlmostEqual(an.pearson(xs, [3 * x + 1 for x in xs]), 1)
        self.assertAlmostEqual(an.spearman(xs, [math.exp(x) for x in xs]), 1)   # 单调但不是直线
        self.assertLess(an.pearson(xs, [math.exp(x) for x in xs]), 0.8)
        self.assertIsNone(an.pearson(xs, [5.0] * 20))
        self.assertEqual(an.ranks([3, 1, 3]), [2.5, 1, 2.5])

    def test_lag(self):
        rnd = random.Random(2)
        x = [rnd.gauss(0, 1) for _ in range(200)]
        y = [None, None, None] + x[:-3]           # y 比 x 晚 3 格
        x[50] = None
        lag, r = an.best_lag(x, y, 0.0)
        self.assertEqual(lag, 3)
        self.assertAlmostEqual(r, 1)
        self.assertEqual(an.best_lag(y, x, 0.0)[0], -3)
        self.assertIsNone(an.best_lag(x, [rnd.gauss(0, 1) for _ in x], 0.0))

    def test_trend(self):
        rnd = random.Random(3)
        up = [(d, 500 + 4 * d + rnd.gauss(0, 10)) for d in range(40) if d not in (7, 8, 20)]
        up[10] = (up[10][0], 5000.0)              # 一天反常，不该带偏斜率
        t = an.trend(up)
        self.assertAlmostEqual(t["slope"], 4, delta=0.4)
        self.assertLess(t["p"], 0.001)
        self.assertIsNone(an.trend(up[:6]))
        self.assertEqual(an.trend([(d, 5.0) for d in range(10)])["p"], 1.0)

    def test_trend_false_alarms(self):
        """前后相关、但没有走势的数据：误报率应接近 5%，远低于不修正自相关时"""
        rnd, hits = random.Random(4), 0
        for _ in range(300):
            v, pts = 0.0, []
            for d in range(60):
                v = 0.5 * v + rnd.gauss(0, 1)
                pts.append((d, v))
            hits += an.trend(pts)["p"] < 0.05
        self.assertLess(hits / 300, 0.12)

    def test_profile(self):
        # 工作日 9 点是 10，周末 9 点是 30
        hours, vals = [], []
        for d in range(20454, 20454 + 14):
            wd = (d + 4) % 7
            hours.append(d * 24 + 9)
            vals.append(30.0 if wd in (0, 6) else 10.0)
        p = an.day_profile(hours, vals)
        self.assertEqual((p["work"]["days"], p["rest"]["days"]), (10, 4))
        self.assertEqual((p["work"]["mid"][9], p["rest"]["mid"][9]), (10, 30))
        self.assertIsNone(p["all"]["mid"][3])

    def test_anomalies(self):
        rnd = random.Random(5)
        base = lambda s: 600 + 300 * math.sin(s % 96 / 96 * 2 * math.pi) + rnd.gauss(0, 8)
        first = 20454 * 96
        slots = list(range(first, first + 30 * 96))
        vals = [base(s) for s in slots]
        hit = first + 25 * 96 + 40
        for k in range(6):
            vals[hit - first + k] += 900
        for k in range(100, 140):
            vals[k] = None
        got = an.anomalies(slots, vals, 60.0, 96, first)
        self.assertEqual([(e["first"], e["last"], e["dir"]) for e in got], [(hit, hit + 5, 1)])
        self.assertEqual(an.anomalies(slots, vals, 60.0, 96, hit + 10), [])      # 只报告范围内的
        self.assertEqual(an.anomalies(slots[:3 * 96], vals[:3 * 96], 60.0, 96, first), [])   # 天数不够，没有"平时"

    def test_anomalies_daily_routine(self):
        """每天固定时间的短促升高是规律，不是反常；换个时间出现才是"""
        first = 20454 * 96
        slots = list(range(first, first + 20 * 96))
        vals = [180.0 if s % 96 in (47, 48) else 100.0 for s in slots]
        self.assertEqual(an.anomalies(slots, vals, 5.0, 96, first), [])
        vals[12 * 96 + 10] = 180.0
        self.assertEqual([e["first"] - first for e in an.anomalies(slots, vals, 5.0, 96, first)], [12 * 96 + 10])

    def test_air_changes(self):
        rnd = random.Random(6)
        for ach in (0.5, 2.0, 6.0):
            pts, t = [], 0
            for _ in range(12):                                   # 一小时平台
                pts.append((t, 1500 + rnd.gauss(0, 3)))
                t += 300
            for k in range(1, 40):                                # 按 ach 次/小时衰减
                pts.append((t, 430 + 1070 * math.exp(-ach * k * 300 / 3600) + rnd.gauss(0, 3)))
                t += 300
            got = an.air_changes(pts, 300)
            self.assertEqual(len(got), 1, ach)
            self.assertAlmostEqual(got[0]["ach"], ach, delta=ach * 0.08)
        self.assertEqual(an.air_changes([(i * 300, 1500 + rnd.gauss(0, 3)) for i in range(50)], 300), [])
        self.assertEqual(an.air_changes([], 300), [])


class TestRollup(unittest.TestCase):
    """汇总从预聚合表算，必须和逐条直接算的一样"""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.store = srv.Store(os.path.join(self.dir.name, "t.db"))
        self.rnd = random.Random(7)

    def put(self, ts, dur, **kw):
        row = {m: None for m in srv.METRICS}
        row.update(kw)
        return ("d", ts) + tuple(row[m] for m in srv.METRICS) + (dur,)

    def random_rows(self, t0, t1):
        rows, ts = [], t0
        while ts < t1:
            dur = 60 if ts < t0 + (t1 - t0) // 2 else 20              # 前半是旧固件，后半是新固件
            if self.rnd.random() < 0.002:
                ts += self.rnd.randrange(600, 20000) // 60 * 60      # 断网
            v = lambda lo, hi: None if self.rnd.random() < 0.05 else round(self.rnd.uniform(lo, hi), 1)
            rows.append(self.put(ts, dur, pm25=v(0, 90), co2=v(400, 1300), t=v(15, 29), rh=v(20, 80), voc=v(50, 300)))
            ts += dur
        return rows

    def ingest(self, rows):
        for i in range(0, len(rows), 500):
            self.store.ingest("d", "x", rows[i:i + 500], "", T0)

    def check(self, t0, t1, tz=28800):
        s = self.store.summary("d", t0, t1, tz, T0 + 90 * DAY)
        with sqlite3.connect(self.store.path) as c:
            rows = c.execute("SELECT ts,dur,%s FROM records WHERE ts>=? AND ts<? ORDER BY ts" % ",".join(srv.METRICS),
                             (t0, t1)).fetchall()
        c.close()
        self.assertEqual(s["n"], len(rows))
        self.assertAlmostEqual(s["covered"], sum(r[1] for r in rows) / 60, places=1)
        for i, m in enumerate(srv.METRICS):
            x, got = s["metrics"][m], [(r[2 + i], r[1], r[0]) for r in rows if r[2 + i] is not None]
            self.assertEqual(x["n"], len(got), m)
            if not got:
                continue
            w = sum(g[1] for g in got)
            self.assertAlmostEqual(x["avg"], sum(g[0] * g[1] for g in got) / w, places=srv.DECIMALS[m] - 1)
            lo, hi = min(got), max(got, key=lambda g: (g[0], -g[2]))
            self.assertEqual((x["min"], x["max"], x["max_ts"]), (lo[0], hi[0], hi[2]))
            self.assertEqual(x["min_ts"], min(g[2] for g in got if g[0] == lo[0]))
            for p in (5, 50, 95):
                acc = 0
                for v, d, _ in sorted(got):
                    acc += d
                    if acc >= w * p / 100:
                        break
                self.assertAlmostEqual(x["p%d" % p], v, delta=srv.BIN_W[m] / 2 + 1e-6)
            lv = [0] * 5
            for v, d, _ in got:
                lv[srv.level_of(m, v)] += d / 60
            for a, b in zip(x["levels"], lv[1:]):
                self.assertAlmostEqual(a, b, places=1)
        days = {}
        for r in rows:
            days[(r[0] + tz) // DAY] = days.get((r[0] + tz) // DAY, 0) + 1
        self.assertEqual({(d["start"] + tz) // DAY: d["n"] for d in s["daily"]}, days)

    def test_same_as_direct(self):
        self.ingest(self.random_rows(T0 + 1234 // 60 * 60, T0 + 8 * DAY))
        for a, b in ((0, 9 * DAY), (DAY + 77, 6 * DAY + 5), (3 * DAY + 100, 3 * DAY + 800), (3 * DAY + 890, 3 * DAY + 910)):
            for tz in (0, 28800, 20700, -34200):     # 含尼泊尔 +5:45、马克萨斯 −9:30
                self.check(T0 + a, T0 + b, tz)

    def test_follows_changes(self):
        rows = self.random_rows(T0, T0 + 4 * DAY)
        late = [r for r in rows if T0 + DAY <= r[1] < T0 + DAY + 7200]
        self.ingest([r for r in rows if r not in late])
        self.check(T0, T0 + 5 * DAY)
        self.ingest(late)                                                   # 断网后补传
        self.check(T0, T0 + 5 * DAY)
        self.ingest([self.put(late[5][1], 60, co2=2222.0)])                 # 同一时刻重发，值变了
        self.check(T0, T0 + 5 * DAY)
        with sqlite3.connect(self.store.path) as c:                         # 不经过服务器、直接改库（如旧版本写入）
            c.execute("UPDATE records SET co2=3333 WHERE ts=?", (rows[-9][1],))
            c.execute("DELETE FROM records WHERE ts BETWEEN ? AND ?", (T0 + 2 * DAY, T0 + 2 * DAY + 5000))
        c.close()
        self.store._ver["d"] += 1
        self.check(T0, T0 + 5 * DAY)
        self.store.purge_before(T0 + DAY + 3000)
        self.check(T0, T0 + 5 * DAY)
        with sqlite3.connect(self.store.path) as c:
            n = c.execute("SELECT count(*) FROM records").fetchone()[0]
        c.close()
        self.assertEqual(self.store.devices()[0]["count"], n)
        self.store.warm()
        self.assertEqual(self.store.devices()[0]["count"], n)

    def test_old_database(self):
        """0.5.0 的库：没有预聚合表，历史数据要补登记"""
        rows = self.random_rows(T0, T0 + 3 * DAY)
        self.ingest(rows)
        with sqlite3.connect(self.store.path) as c:
            for t in ("rollup", "histo", "dirty_slot", "dirty_day"):
                c.execute("DROP TABLE " + t)
            for t in ("ins", "upd", "del"):
                c.execute("DROP TRIGGER IF EXISTS records_" + t)
            c.execute("PRAGMA user_version=0")
        c.close()
        self.store = srv.Store(self.store.path)
        self.assertEqual(self.store.devices()[0]["count"], len(rows))
        self.check(T0, T0 + 4 * DAY)

    def test_concurrent(self):
        """预聚合、上传、看网页同时进行：都不报错，最后的结果也对"""
        rows = self.random_rows(T0, T0 + 6 * DAY)
        self.ingest(rows[::2])
        errors, stop = [], threading.Event()

        def run(fn):
            try:
                while not stop.is_set():
                    fn()
            except Exception as e:
                errors.append(repr(e))
        jobs = [lambda: self.store.summary("d", T0, T0 + 7 * DAY, 28800, T0 + 90 * DAY), self.store.warm,
                lambda: self.store.series("d", T0, T0 + 7 * DAY, 100), self.store.devices]
        ts = [threading.Thread(target=run, args=(j,)) for j in jobs]
        for t in ts:
            t.start()
        for i in range(1, len(rows), 200):
            self.store.ingest("d", "x", rows[i:i + 200:2], "", T0)
        stop.set()
        for t in ts:
            t.join()
        self.assertEqual(errors, [])
        self.check(T0, T0 + 7 * DAY)

    def test_average_weighted_by_duration(self):
        # 一小时旧数据（60 s 一条，600）+ 一小时新数据（20 s 一条，1000）：平均是 800，不是偏向条数多的 900
        self.ingest([self.put(T0 + 60 * i, 60, co2=600.0) for i in range(60)]
                    + [self.put(T0 + 3600 + 20 * i, 20, co2=1000.0) for i in range(180)])
        s = self.store.summary("d", T0, T0 + 7200, 0, T0 + 7200)
        self.assertEqual(s["metrics"]["co2"]["avg"], 800)
        self.assertEqual(s["metrics"]["co2"]["p50"], 600)
        self.assertEqual(self.store.series("d", T0, T0 + 7200, 1)["avg"]["co2"], [800])

    def test_series_step(self):
        self.ingest([self.put(T0 + 60 * i, 60, co2=600.0) for i in range(60)])
        self.assertEqual(self.store.series("d", T0, T0 + 3600, 720)["step"], 60)   # 不细过记录本身
        self.ingest([self.put(T0 + 3600 + 60 * i, 60, co2=600.0) for i in range(47 * 60)])
        s = self.store.series("d", T0, T0 + 2 * DAY, 2, 28800)
        self.assertEqual(s["ts"], [T0 - 28800, T0 + DAY - 28800, T0 + 2 * DAY - 28800])   # 按当地零点分段

    def test_episode_hold(self):
        v = [1300.0] * 10 + [1150.0] * 10 + [1300.0] * 10 + [900.0] * 10 + [1300.0] * 5   # 1150 高于九成线 1080
        self.ingest([self.put(T0 + 60 * i, 60, co2=x) for i, x in enumerate(v)])
        e = self.store.summary("d", T0, T0 + DAY, 0, T0 + DAY)["episodes"]
        self.assertEqual([(x["start"] - T0, x["end"] - T0, x["minutes"]) for x in e], [(2400, 2700, 5), (0, 1800, 20)])
        self.ingest([self.put(T0 + 60 * i, 60, co2=x) for i, x in enumerate([1300.0] + [1150.0] * 40 + [1300.0])])
        e = self.store.summary("d", T0, T0 + 42 * 60, 0, T0 + DAY)["episodes"]
        self.assertEqual(len(e), 2)                                          # 停在线下太久，不算一段

    def test_prev_same_clock(self):
        # 昨天每个钟点 600+钟点，今天多 100。看下午 6 小时，应和昨天下午比
        rows = [self.put(T0 + 60 * i, 60, co2=600.0 + i // 60 % 24 + (100 if i >= 1440 else 0)) for i in range(2880)]
        self.ingest(rows)
        s = self.store.summary("d", T0 + DAY + 12 * 3600, T0 + DAY + 18 * 3600, 0, T0 + 2 * DAY)
        self.assertEqual(s["prev"]["days"], 1)
        self.assertAlmostEqual(s["metrics"]["co2"]["avg"] - s["prev"]["metrics"]["co2"]["avg"], 100, places=1)
        self.assertIsNone(self.store.summary("d", T0, T0 + DAY, 0, T0 + 2 * DAY)["prev"])   # 前一天没有数据


if __name__ == "__main__":
    unittest.main()
