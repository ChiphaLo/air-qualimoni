"""服务器测试：python -m unittest discover -s tests（在 server 目录下运行）"""
import base64
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import airmon_server as srv  # noqa: E402
import airmon_update as upd  # noqa: E402

TOKEN = "s3cret-token"
NOW = int(time.time()) // 60 * 60
HOUR = int(time.time()) // 3600 * 3600 - 7200  # 两小时前的整点，聚合段与它对齐


def rec(ts, **kw):
    r = {k: None for k in srv.METRICS}
    r["ts"] = ts
    r.update(kw)
    return r


class ServerCase(unittest.TestCase):
    view_password = ""

    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.app = srv.make_app(os.path.join(self.tmp, "t.db"), [TOKEN], self.view_password)
        self.httpd = srv.make_server(self.app, "127.0.0.1", 0)
        self.base = "http://127.0.0.1:%d" % self.httpd.server_address[1]
        self.th = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.th.start()

    def tearDown(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        shutil.rmtree(self.tmp, ignore_errors=True)

    def req(self, method, path, body=None, headers=None):
        data = body if isinstance(body, (bytes, type(None))) else json.dumps(body).encode()
        r = urllib.request.Request(self.base + path, data=data, method=method, headers=headers or {})
        try:
            with urllib.request.urlopen(r, timeout=10) as resp:
                return resp.status, dict(resp.headers), resp.read()
        except urllib.error.HTTPError as e:
            with e:
                return e.code, dict(e.headers), e.read()

    def upload(self, records, device="am-1a2b3c", token=TOKEN, raw=None):
        h = {"Content-Type": "application/json"}
        if token:
            h["Authorization"] = "Bearer " + token
        body = raw if raw is not None else {"device": device, "fw": "0.1.0", "records": records}
        code, _, data = self.req("POST", "/api/v1/ingest", body, h)
        return code, json.loads(data) if data else None

    def get_json(self, path, headers=None):
        code, _, data = self.req("GET", path, None, headers)
        self.assertEqual(code, 200, data)
        return json.loads(data)


class TestIngest(ServerCase):
    def test_documented_example(self):
        # am_upload.h 里写的例子
        body = ('{"device":"am-1a2b3c","fw":"0.1.0","records":[{"ts":%d,"pm1":3.2,"pm25":5.1,"pm4":5.9,"pm10":6.2,'
                '"co2":612,"t":23.4,"rh":45.2,"voc":102,"nox":1}]}' % NOW).encode()
        code, res = self.upload(None, raw=body)
        self.assertEqual((code, res), (200, {"accepted": 1, "skipped": 0}))
        d = self.get_json("/api/v1/devices")["devices"]
        self.assertEqual(len(d), 1)
        self.assertEqual(d[0]["id"], "am-1a2b3c")
        self.assertEqual(d[0]["fw"], "0.1.0")
        self.assertEqual(d[0]["latest"]["co2"], 612)
        self.assertEqual(d[0]["count"], 1)

    def test_token(self):
        self.assertEqual(self.upload([rec(NOW, co2=500)], token=None)[0], 401)
        self.assertEqual(self.upload([rec(NOW, co2=500)], token="wrong")[0], 401)
        self.assertEqual(self.get_json("/api/v1/devices")["devices"], [])

    def test_resend_is_idempotent(self):
        self.upload([rec(NOW, co2=500), rec(NOW + 60, co2=510)])
        self.upload([rec(NOW + 60, co2=520), rec(NOW + 120, co2=530)])  # 设备没收到应答又重发了一次
        d = self.get_json("/api/v1/devices")["devices"][0]
        self.assertEqual(d["count"], 3)
        self.assertEqual(d["latest"], dict(rec(NOW + 120, co2=530), dur=60))
        s = self.get_json("/api/v1/series?device=am-1a2b3c&from=%d&to=%d&points=100" % (NOW, NOW + 180))
        self.assertEqual(s["avg"]["co2"], [500, 520, 530])

    def test_bad_records_are_skipped_not_rejected(self):
        code, res = self.upload([
            rec(NOW, co2=500),
            rec(1000, co2=500),                    # 没对过时
            rec(NOW + 86400, co2=500),             # 在未来
            {"ts": "x"}, "junk", 5, {"co2": 1},    # 格式不对
            rec(NOW + 60, co2="600"),              # 值不是数
            rec(NOW + 120, co2=99999, pm25=-3, t=23.5),  # 超量程的值记为缺测，记录保留
        ])
        self.assertEqual((code, res), (200, {"accepted": 2, "skipped": 7}))
        latest = self.get_json("/api/v1/devices")["devices"][0]["latest"]
        self.assertIsNone(latest["co2"])
        self.assertIsNone(latest["pm25"])
        self.assertEqual(latest["t"], 23.5)

    def test_bad_requests(self):
        self.assertEqual(self.upload(None, raw=b"{not json")[0], 400)
        self.assertEqual(self.upload(None, raw=b"[]")[0], 400)
        self.assertEqual(self.upload([rec(NOW)], device="../etc")[0], 400)
        self.assertEqual(self.upload(None, raw={"device": "a", "records": {}})[0], 400)
        self.assertEqual(self.upload([rec(NOW + i * 60) for i in range(srv.MAX_RECORDS + 1)])[0], 413)
        h = {"Authorization": "Bearer " + TOKEN, "Content-Length": str(srv.MAX_BODY + 1)}
        r = urllib.request.Request(self.base + "/api/v1/ingest", data=b"x", method="POST", headers=h)
        with self.assertRaises(urllib.error.HTTPError) as cm:
            urllib.request.urlopen(r, timeout=10)
        cm.exception.close()
        self.assertEqual(cm.exception.code, 413)

    def test_firmware_serializer(self):
        """用固件的 C 代码生成请求体（需要 gcc；没有就跳过）"""
        gcc = shutil.which("gcc")
        if not gcc:
            self.skipTest("没有 gcc")
        core = HERE.parent.parent / "firmware" / "components" / "am_core"
        exe = os.path.join(self.tmp, "fw_body.exe")
        subprocess.run([gcc, "-std=c99", "-O1", "-I", str(core / "include"), str(HERE / "fw_body.c"),
                        str(core / "src" / "am_upload.c"), str(core / "src" / "am_level.c"), "-lm", "-o", exe],
                       check=True)
        body = subprocess.run([exe, str(NOW)], check=True, capture_output=True).stdout
        code, res = self.upload(None, raw=body)
        self.assertEqual((code, res), (200, {"accepted": 3, "skipped": 0}))
        s = self.get_json("/api/v1/series?device=am-1a2b3c&from=%d&to=%d" % (NOW, NOW + 60))
        self.assertEqual(s["step"], 20)  # 固件 20 s 一条，短时间段直接给原始粒度
        self.assertEqual(s["avg"]["pm1"], [10, 11, 12])
        self.assertEqual(s["avg"]["co2"], [50, None, 52])
        self.assertEqual(s["avg"]["t"], [60, 61, None])
        self.assertEqual(s["avg"]["nox"], [90, 91, 92])
        self.assertEqual(self.get_json("/api/v1/devices")["devices"][0]["latest"]["dur"], 20)

    def test_period(self):
        self.assertEqual(self.upload(None, raw={"device": "am-1a2b3c", "period": 0, "records": [rec(NOW)]})[0], 400)
        self.assertEqual(self.upload(None, raw={"device": "am-1a2b3c", "period": "20", "records": [rec(NOW)]})[0], 400)
        self.assertEqual(self.upload([rec(NOW, co2=500)])[0], 200)  # 不带 period 的旧固件：按一分钟算
        self.assertEqual(self.get_json("/api/v1/devices")["devices"][0]["latest"]["dur"], 60)


class TestRead(ServerCase):
    def fill(self, n=120, device="am-1a2b3c"):
        # co2 每分钟加 1；温度在第 30 分钟起缺测 20 分钟
        recs = [rec(HOUR + 60 * i, co2=400 + i, t=None if 30 <= i < 50 else 20.0) for i in range(n)]
        for i in range(0, n, 60):
            self.assertEqual(self.upload(recs[i:i + 60], device=device)[0], 200)

    def test_series_buckets(self):
        self.fill()
        s = self.get_json("/api/v1/series?device=am-1a2b3c&from=%d&to=%d&points=12" % (HOUR, HOUR + 7200))
        self.assertEqual(s["step"], 600)
        self.assertEqual(s["ts"], [HOUR + 600 * i for i in range(12)])
        self.assertEqual(s["min"]["co2"][0], 400)
        self.assertEqual(s["max"]["co2"][0], 409)
        self.assertEqual(s["avg"]["co2"][0], 404.5)
        self.assertEqual([s["avg"]["t"][i] for i in (2, 3, 4, 5)], [20, None, None, 20])  # 第 30–49 分钟缺测
        # 不对齐的时间段：两头各多出半段，段的边界不随查询起点变化
        s2 = self.get_json("/api/v1/series?device=am-1a2b3c&from=%d&to=%d&points=12" % (HOUR + 300, HOUR + 7500))
        self.assertEqual(s2["ts"][:2], [HOUR, HOUR + 600])
        # 段长取整：2 小时分 11 段 → 不是 655 s，而是 900 s
        s3 = self.get_json("/api/v1/series?device=am-1a2b3c&from=%d&to=%d&points=11" % (HOUR, HOUR + 7200))
        self.assertEqual(s3["step"], 900)
        self.assertEqual(len(s3["ts"]), 8)
        st = s["stats"]["co2"]
        self.assertEqual((st["min"], st["max"], st["n"]), (400, 519, 120))
        self.assertEqual(s["stats"]["t"]["n"], 100)
        self.assertIsNone(s["stats"]["pm25"]["avg"])

    def test_series_params(self):
        self.fill(10)
        code, _, _ = self.req("GET", "/api/v1/series?device=am-1a2b3c&from=10&to=5")
        self.assertEqual(code, 400)
        code, _, _ = self.req("GET", "/api/v1/series?device=bad/dev")
        self.assertEqual(code, 400)
        code, _, _ = self.req("GET", "/api/v1/series?device=am-1a2b3c&from=0&to=%d" % NOW)
        self.assertEqual(code, 400)  # 太长
        s = self.get_json("/api/v1/series?device=nobody")
        self.assertEqual(s["ts"], [])

    def test_export_csv(self):
        self.fill(3)
        code, h, data = self.req("GET", "/api/v1/export.csv?device=am-1a2b3c&from=%d&to=%d" % (HOUR, HOUR + 7200))
        self.assertEqual(code, 200)
        self.assertIn("attachment", h["Content-Disposition"])
        lines = data.decode().splitlines()
        self.assertEqual(lines[0], "ts,utc,pm1,pm25,pm4,pm10,co2,t,rh,voc,nox")
        self.assertEqual(len(lines), 4)
        cells = lines[1].split(",")
        self.assertEqual(cells[0], str(HOUR))
        self.assertTrue(cells[1].endswith("Z"))
        self.assertEqual(cells[6], "400.0")
        self.assertEqual(cells[7], "20.00")
        self.assertEqual(cells[2], "")

    def test_export_averages(self):
        self.fill(120)
        q = "/api/v1/export.csv?device=am-1a2b3c&from=%d&to=%d" % (HOUR, HOUR + 7200)
        code, h, data = self.req("GET", q + "&step=3600")
        lines = data.decode().splitlines()
        self.assertEqual((code, len(lines)), (200, 3))
        self.assertIn("_hourly.csv", h["Content-Disposition"])
        cells = lines[1].split(",")
        self.assertEqual((cells[0], cells[6], cells[7]), (str(HOUR), "429.5", "20.00"))
        self.assertEqual(self.req("GET", q + "&step=60")[0], 400)

    def test_rename_and_multi_device(self):
        self.fill(2, "am-aaaaaa")
        self.fill(2, "am-bbbbbb")
        code, _, _ = self.req("POST", "/api/v1/devices/am-aaaaaa", {"name": "  客厅  "})
        self.assertEqual(code, 200)
        code, _, _ = self.req("POST", "/api/v1/devices/nobody", {"name": "x"})
        self.assertEqual(code, 404)
        d = {x["id"]: x for x in self.get_json("/api/v1/devices")["devices"]}
        self.assertEqual(d["am-aaaaaa"]["name"], "客厅")
        self.assertEqual(d["am-bbbbbb"]["name"], "")

    def test_web_files(self):
        for path, ctype in (("/", "text/html"), ("/app.js", "text/javascript"), ("/style.css", "text/css"),
                            ("/theme.js", "text/javascript"), ("/favicon.svg", "image/svg+xml")):
            code, h, data = self.req("GET", path)
            self.assertEqual(code, 200, path)
            self.assertTrue(h["Content-Type"].startswith(ctype), path)
            self.assertIn("default-src 'self'", h["Content-Security-Policy"])
            self.assertGreater(len(data), 100)
        self.assertEqual(self.req("GET", "/../airmon_server.py")[0], 404)
        self.assertEqual(self.req("GET", "/nothing")[0], 404)

    def test_purge(self):
        self.fill(120)
        self.assertEqual(self.app.store.purge_before(HOUR + 3600), 60)
        self.assertEqual(self.get_json("/api/v1/devices")["devices"][0]["count"], 60)


class TestSummary(ServerCase):
    DAY0 = NOW // 86400 * 86400 - 3 * 86400  # 三天前的 UTC 零点
    T0 = DAY0 + 15 * 3600                    # 从 UTC 15:00（东八区 23:00）开始，跨东八区的零点

    def ts(self, i):
        return self.T0 + 60 * i

    def fill(self):
        recs = []
        for i in range(180):
            if i in (144, 145):  # 断了两分钟
                continue
            co2 = 700 if i < 60 else 1300 if i < 90 else 1250 if 140 <= i < 150 else 2500 if i == 150 else 600
            recs.append(rec(self.ts(i), co2=co2, voc=co2 / 10, pm25=i * 0.1, t=30.0 if i < 10 else 22.0))
        for k in range(0, len(recs), 60):
            self.assertEqual(self.upload(recs[k:k + 60])[0], 200)

    def summary(self, tz=0, **kw):
        q = "device=am-1a2b3c&from=%d&to=%d&tz=%d" % (kw.get("t0", self.DAY0), kw.get("t1", self.DAY0 + 86400), tz)
        return self.get_json("/api/v1/summary?" + q)

    def test_stats_levels(self):
        self.fill()
        s = self.summary()
        co2 = s["metrics"]["co2"]
        self.assertEqual((s["n"], s["expected"]), (178, 540))
        self.assertEqual(co2["n"], 178)
        self.assertEqual(co2["levels"], [139, 0, 38, 1])
        self.assertEqual((co2["min"], co2["max"], co2["p50"], co2["p95"]), (600, 2500, 700, 1300))
        self.assertEqual((co2["min_ts"], co2["max_ts"]), (self.ts(90), self.ts(150)))
        self.assertEqual(s["metrics"]["t"]["levels"], [168, 0, 10])  # 温度只有三档
        self.assertEqual(s["metrics"]["rh"]["n"], 0)
        self.assertIsNone(s["metrics"]["rh"]["avg"])
        self.assertEqual(s["overall"]["levels"], [0, 139, 0, 38, 1])  # 第 150 分钟 CO2 很差，VOC 只是较差

    def test_days_hours(self):
        self.fill()
        s = self.summary(tz=480)
        self.assertEqual([d["n"] for d in s["daily"]], [60, 118])
        self.assertEqual([d["start"] for d in s["daily"]], [self.DAY0 - 8 * 3600, self.DAY0 + 16 * 3600])
        self.assertEqual(s["daily"][0]["avg"]["co2"], 700)
        self.assertEqual(s["hours"]["co2"][23], 700)  # 东八区 23 点
        s0 = self.summary(tz=0)
        self.assertEqual([d["n"] for d in s0["daily"]], [178])
        self.assertEqual(s0["hours"]["co2"][16], 950)
        self.assertEqual(s0["hours"]["co2"][0], None)
        self.assertEqual(s0["heat"]["ts"], [self.DAY0 + h * 3600 for h in (15, 16, 17)])
        self.assertEqual(s0["heat"]["avg"]["co2"][0], 700)
        # 时间段超过两个月就不给逐小时数据
        long = self.summary(t0=self.DAY0 - 70 * 86400)
        self.assertIsNone(long["heat"])
        self.assertEqual(long["n"], 178)

    def test_episodes(self):
        self.fill()
        s = self.summary()
        self.assertIsNone(s["corr"])  # 只有 3 个小时，不给相关系数
        eps = [(e["metric"], e["start"], e["end"], e["minutes"], e["peak"], e["level"]) for e in s["episodes"]]
        self.assertEqual(s["episodes_total"], 3)
        self.assertEqual(eps, [
            ("voc", self.ts(150), self.ts(151), 1, 250, 3),
            ("co2", self.ts(140), self.ts(151), 9, 2500, 4),  # 中间断的两分钟不拆成两段
            ("co2", self.ts(60), self.ts(90), 30, 1300, 3),
        ])

    def test_corr(self):
        # 8 小时：CO2 逐时上升，VOC 与它成正比，温度逐时下降，湿度每小时来回跳
        recs = []
        for i in range(8 * 60):
            h = i // 60
            co2 = 500 + 50 * h
            recs.append(rec(self.ts(i), co2=co2, voc=co2 / 10, t=25.0 - h, rh=40.0 + 10 * (h % 2), pm25=5.0))
        for k in range(0, len(recs), 60):
            self.upload(recs[k:k + 60])
        c = self.summary()["corr"]
        self.assertEqual(c["keys"], ["pm25", "co2", "t", "rh", "voc"])
        r = lambda a, b: c["r"][c["keys"].index(a)][c["keys"].index(b)]
        self.assertEqual((r("co2", "voc"), r("voc", "co2"), r("co2", "t"), r("co2", "co2")), (1.0, 1.0, -1.0, 1.0))
        self.assertIsNone(r("pm25", "co2"))  # PM2.5 一直不变
        self.assertLess(abs(r("co2", "rh")), 0.3)

    def test_cache_and_params(self):
        self.fill()
        self.assertEqual(self.summary()["n"], 178)
        self.assertEqual(self.summary()["n"], 178)
        self.upload([rec(self.ts(180), co2=600)])
        self.assertEqual(self.summary()["n"], 179)  # 有新数据，缓存作废
        self.assertEqual(self.summary(tz=99999)["tz"], srv.TZ_MAX_MIN)
        code, _, _ = self.req("GET", "/api/v1/summary?device=../x")
        self.assertEqual(code, 400)
        empty = self.get_json("/api/v1/summary?device=nobody")
        self.assertEqual((empty["n"], empty["daily"], empty["episodes"]), (0, [], []))

    def test_20s_records(self):
        # 新固件 20 s 一条：分钟数按记录时长算，和一分钟一条的旧数据混在一起也对
        old = [rec(self.ts(i), co2=600) for i in range(10)]                        # 10 分钟旧数据
        new = [rec(self.ts(10) + 20 * i, co2=1300 if i < 9 else 600) for i in range(30)]  # 10 分钟新数据
        self.assertEqual(self.upload(old)[0], 200)
        body = {"device": "am-1a2b3c", "fw": "0.1.1", "period": 20, "records": new}
        self.assertEqual(self.upload(None, raw=body)[0], 200)
        s = self.summary()
        self.assertEqual((s["n"], s["covered"]), (40, 20))
        self.assertEqual(s["metrics"]["co2"]["levels"], [17, 0, 3, 0])
        self.assertEqual(s["overall"]["levels"], [0, 17, 0, 3, 0])
        self.assertEqual([(e["start"], e["end"], e["minutes"]) for e in s["episodes"]],
                         [(self.ts(10), self.ts(13), 3)])
        new2 = [rec(self.ts(20) + 20 * i, co2=1300) for i in range(2)]  # 40 s 的一段
        self.upload(None, raw=dict(body, records=new2))
        e = self.summary()["episodes"][0]
        self.assertEqual((e["start"], e["minutes"]), (self.ts(20), 0.67))


class TestViewPassword(ServerCase):
    view_password = "看看"

    def test_basic_auth(self):
        self.assertEqual(self.req("GET", "/")[0], 401)
        self.assertEqual(self.req("GET", "/api/v1/devices")[0], 401)
        self.assertEqual(self.req("GET", "/healthz")[0], 200)
        bad = {"Authorization": "Basic " + base64.b64encode("x:错".encode()).decode()}
        self.assertEqual(self.req("GET", "/", None, bad)[0], 401)
        good = {"Authorization": "Basic " + base64.b64encode("any:看看".encode()).decode()}
        self.assertEqual(self.req("GET", "/", None, good)[0], 200)
        # 设备上传只看令牌，不受网页密码影响
        self.assertEqual(self.upload([rec(NOW, co2=500)])[0], 200)
        code, _, _ = self.req("POST", "/api/v1/devices/am-1a2b3c", {"name": "x"})
        self.assertEqual(code, 401)


class TestOpen(ServerCase):
    def setUp(self):
        super().setUp()
        self.app.tokens = []

    def test_no_token_configured(self):
        self.assertEqual(self.upload([rec(NOW, co2=500)], token=None)[0], 200)


class TestUpdate(ServerCase):
    """网页上的“更新”：查版本、写请求文件、读进度"""
    JSON = {"Content-Type": "application/json"}
    AUTH = dict(JSON, Authorization="Bearer " + TOKEN)

    def setUp(self):
        super().setUp()
        self.latest = "99.0.0"
        self.calls = 0
        self.up = self.app.updater = srv.Updater("o/r", os.path.join(self.tmp, "req"), os.path.join(self.tmp, "state"),
                                                 self.fetch)

    def fetch(self, repo):
        self.calls += 1
        if isinstance(self.latest, Exception):
            raise self.latest
        return self.latest and {"version": self.latest}

    def state(self, state, version="", error="", at=None):
        self.up.state.write_text(json.dumps({"state": state, "version": version, "error": error,
                                             "at": time.time() if at is None else at}))

    def get(self, q=""):
        return self.get_json("/api/v1/update" + q)

    def test_check(self):
        s = self.get()
        self.assertEqual((s["version"], s["latest"], s["checked"], s["state"], s["token"]),
                         (srv.VERSION, "99.0.0", True, "", True))
        self.get("?check=1")
        self.assertEqual(self.calls, 1)      # 短时间内不重复查
        for same in (srv.VERSION, "0.0.1", None):
            self.up._at, self.latest = None, same
            self.assertIsNone(self.get()["latest"])
        self.up._at, self.latest = None, OSError("断网")
        s = self.get()
        self.assertEqual((s["checked"], s["latest"]), (False, None))

    def test_auth(self):
        post = lambda h: self.req("POST", "/api/v1/update", {}, h)[0]
        self.assertEqual(post(self.JSON), 401)
        self.assertEqual(post(dict(self.JSON, Authorization="Bearer x")), 401)
        self.assertEqual(post({"Authorization": "Bearer " + TOKEN, "Content-Type": "text/plain"}), 415)
        self.app.view_password = "pw"        # 设了网页密码就只认网页密码
        self.assertEqual(post(self.AUTH), 401)
        self.app.view_password = ""
        self.app.tokens = []                 # 没有任何凭据时不许更新
        self.assertEqual(post(self.JSON), 401)
        self.assertFalse(self.up.request.exists())
        self.app.view_password = "pw"
        basic = "Basic " + base64.b64encode(b"x:pw").decode()
        self.assertEqual(post(dict(self.JSON, Authorization=basic)), 202)
        self.assertTrue(self.up.request.exists())

    def test_progress(self):
        code, _, body = self.req("POST", "/api/v1/update", {}, self.AUTH)
        self.assertEqual((code, json.loads(body)["state"]), (202, "running"))
        os.utime(self.up.request, (time.time() - 60,) * 2)      # 没人来取
        self.assertEqual(self.get()["state"], "failed")
        self.up.request.unlink()
        self.state("running", "99.0.0")
        self.assertEqual((self.get()["state"], self.get()["latest"]), ("running", "99.0.0"))
        self.state("running", "99.0.0", at=time.time() - 3600)
        self.assertEqual(self.get()["error"], "更新中断")
        self.state("failed", "99.0.0", "校验不符")
        self.assertEqual((self.get()["state"], self.get()["error"]), ("failed", "校验不符"))
        self.state("failed", "98.0.0", "校验不符")              # 又出了更新的版本，旧的失败不再提示
        self.assertEqual(self.get()["state"], "")
        self.state("ok", "99.0.0")
        self.assertEqual(self.get()["state"], "")

    def test_disabled(self):
        self.app.updater = None
        self.assertEqual(self.get(), {"version": srv.VERSION, "enabled": False})
        self.assertEqual(self.req("POST", "/api/v1/update", {}, self.AUTH)[0], 404)


class TestUpdater(unittest.TestCase):
    """airmon_update.py：挑版本、核对发布包、失败退回"""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, str(self.tmp), True)
        self.app, units, conf = self.tmp / "app", self.tmp / "units", self.tmp / "airmon.env"
        self.app.mkdir()
        units.mkdir()
        (self.app / "airmon_server.py").write_text('VERSION = "1.0.0"\n')
        (units / "airmon.service").write_text("old")
        conf.write_text("A=1\n")
        self.request = self.tmp / "update.request"
        self.pkg = self.package("1.1.0")
        self.digest = hashlib.sha256(self.pkg).hexdigest()
        self.systemctl = []
        fake = {
            "APP_DIR": self.app, "UNIT_DIR": units, "CONF": conf, "REQUEST": self.request, "STATE": self.tmp / "state.json",
            "latest_release": lambda repo, t: {"version": "1.1.0", "url": "u", "sha256": self.digest},
            "_get": lambda url, t, limit: self.pkg, "install": self.install,
        }
        for k, v in fake.items():
            p = mock.patch.object(upd, k, v)
            p.start()
            self.addCleanup(p.stop)
        p = mock.patch.object(upd.subprocess, "run", lambda a, **kw: self.systemctl.append(a[1:]))
        p.start()
        self.addCleanup(p.stop)
        self.install_error = None

    def package(self, version, name="server/airmon_server.py"):
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w:gz") as t:
            for n, text in ((name, 'VERSION = "%s"\n' % version), ("server/deploy/install.sh", "exit 0\n")):
                info = tarfile.TarInfo(n)
                info.size = len(text)
                t.addfile(info, io.BytesIO(text.encode()))
        return buf.getvalue()

    def install(self, src, version):
        shutil.copy(str(src / "airmon_server.py"), str(self.app))
        (upd.UNIT_DIR / "airmon.service").write_text("new")
        if self.install_error:
            raise self.install_error

    def run_main(self):
        self.request.write_bytes(b"")
        with mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()):
            code = upd.main()
        self.assertFalse(self.request.exists())
        return code, json.loads(upd.STATE.read_text(encoding="utf-8")), upd.file_version(self.app / "airmon_server.py")

    def test_ok(self):
        code, s, v = self.run_main()
        self.assertEqual((code, s["state"], s["version"], v), (0, "ok", "1.1.0", "1.1.0"))
        code, s, v = self.run_main()         # 已经是最新：什么都不做
        self.assertEqual((code, s["state"], v), (0, "ok", "1.1.0"))

    def test_rollback(self):
        for err in (upd.UpdateError("服务没有正常启动"), SystemExit("更新超时")):
            self.install_error = err
            code, s, v = self.run_main()
            self.assertEqual((code, s["state"], s["error"], v), (1, "failed", err.args[0], "1.0.0"))
            self.assertEqual((upd.UNIT_DIR / "airmon.service").read_text(), "old")
            self.assertEqual(self.systemctl[-2:], [["daemon-reload"], ["restart", "airmon"]])

    def test_bad_package(self):
        self.digest = "0" * 64
        self.assertEqual(self.run_main()[1]["error"], "下载的文件校验不符")
        self.digest = ""
        for pkg in (self.package("1.2.0"), self.package("1.1.0", "../airmon_server.py"), b"not a tar"):
            self.pkg = pkg
            code, s, v = self.run_main()
            self.assertEqual((code, s["state"], s["version"], v), (1, "failed", "1.1.0", "1.0.0"))
        self.assertEqual(self.systemctl, [])  # 核对没过，没有动过正在运行的服务

    def test_pick_release(self):
        def r(tag, asset=upd.ASSET, **kw):
            return dict({"tag_name": tag, "assets": [{"name": asset, "browser_download_url": tag, "digest": "sha256:ab"}]}, **kw)
        got = upd.pick_release([r("v9.9.9"), r("server-v0.9.0"), r("server-v0.10.0"), r("server-v1.0.0", draft=True),
                                r("server-v1.1.0", prerelease=True), r("server-v1.2.0", "firmware.bin"), r("server-v2.0")])
        self.assertEqual(got, {"version": "0.10.0", "url": "server-v0.10.0", "sha256": "ab"})
        self.assertIsNone(upd.pick_release([r("v0.3.0")]))


if __name__ == "__main__":
    unittest.main()
