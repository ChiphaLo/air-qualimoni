#!/usr/bin/env python3
"""假装是一台监测仪往服务器上传数据，用来在没有硬件时试用网页。

    python tools/fake_device.py --url http://127.0.0.1:8080/api/v1/ingest --token <令牌> --days 7
    python tools/fake_device.py ... --live        # 补完历史后每分钟再传一条

数据按一天里的作息模拟：做饭时 PM2.5 和 VOC 升高，晚上人在家 CO2 升高。请求格式与固件完全一致。
"""
import argparse
import json
import math
import random
import time
import urllib.error
import urllib.request


def env_at(ts, rnd):
    hour = ((ts + 8 * 3600) % 86400) / 3600.0  # 北京时间

    def bump(c, w):
        d = min(abs(hour - c), 24 - abs(hour - c)) / w
        return math.exp(-d * d)

    day = ts // 86400
    cook = bump(12.2, 0.35) + 1.3 * bump(18.7, 0.45) + 0.5 * bump(7.4, 0.25)
    home = bump(21.0, 2.6) + 0.7 * bump(3.0, 3.5)
    if day % 7 in (2, 3):  # 周末在家更多
        home += 0.5 * bump(14.0, 3.0)
    j = lambda s: rnd.gauss(0, s)
    pm25 = max(1.0, 7 + 30 * cook + 3 * math.sin(ts / 2700.0) + j(0.8))
    rec = {
        "ts": ts,
        "pm1": round(pm25 * 0.72, 2), "pm25": round(pm25, 2), "pm4": round(pm25 * 1.12, 2), "pm10": round(pm25 * 1.25, 2),
        "co2": round(440 + 620 * home + 140 * cook + 30 * math.sin(ts / 3100.0) + j(6), 1),
        "t": round(23.2 + 1.8 * bump(15, 4) - 1.2 * bump(5, 3) + 0.15 * math.sin(ts / 5000.0) + j(0.03), 2),
        "rh": round(47 - 5 * bump(15, 4) + 6 * cook + 1.5 * math.sin(ts / 4300.0) + j(0.2), 2),
        "voc": round(max(1.0, 95 + 130 * cook + 25 * home + j(3)), 1),
        "nox": round(max(1.0, 1 + 9 * cook + j(0.2)), 1),
    }
    return rec


def post(url, token, device, recs):
    body = json.dumps({"device": device, "fw": "0.1.0-fake", "records": recs}, separators=(",", ":")).encode()
    req = urllib.request.Request(url, data=body, method="POST", headers={"Content-Type": "application/json"})
    if token:
        req.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(req, timeout=10) as r:
        return r.status, json.loads(r.read())


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--url", default="http://127.0.0.1:8080/api/v1/ingest")
    ap.add_argument("--token", default="")
    ap.add_argument("--device", default="am-demo01")
    ap.add_argument("--days", type=float, default=7)
    ap.add_argument("--batch", type=int, default=60, help="每批条数，固件是 60")
    ap.add_argument("--gap", action="store_true", help="在历史里留一段 3 小时的断网空白")
    ap.add_argument("--live", action="store_true")
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()

    rnd = random.Random(a.seed)
    now = int(time.time()) // 60 * 60
    start = now - int(a.days * 86400)
    gap = (now - 86400 - 5 * 3600, now - 86400 - 2 * 3600) if a.gap else (0, 0)
    recs = [env_at(ts, rnd) for ts in range(start, now, 60) if not gap[0] <= ts < gap[1]]
    sent = 0
    for i in range(0, len(recs), a.batch):
        status, res = post(a.url, a.token, a.device, recs[i:i + a.batch])
        sent += res.get("accepted", 0)
    print("已上传 %d 条历史记录（%s）" % (sent, a.device))

    while a.live:
        time.sleep(60 - time.time() % 60 + 1)
        ts = int(time.time()) // 60 * 60 - 60
        try:
            post(a.url, a.token, a.device, [env_at(ts, rnd)])
        except (urllib.error.URLError, OSError) as e:
            print("上传失败:", e)


if __name__ == "__main__":
    main()
