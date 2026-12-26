#!/usr/bin/env python3
"""从 GitHub 更新数据服务器。

服务器进程（airmon 用户）没有改程序的权限。网页上点“更新”时它只写一个请求文件，systemd 的 airmon-update.path
看到后以 root 运行本脚本：取仓库里最新的 server-vX.Y.Z，核对后运行其中的 install.sh；装不上或起不来就换回原来的。
请求文件的内容不会被读取，装什么完全由这里决定。

也可以不经过网页：sudo systemctl start airmon-update
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
from pathlib import Path

DEFAULT_REPO = "ChiphaLo/air-qualimoni"
ASSET = "airmon-server.tar.gz"
TAG_RE = re.compile(r"server-v(\d+\.\d+\.\d+)")
MAX_ASSET = 20 << 20

APP_DIR = Path("/opt/airmon")
CONF = Path("/etc/airmon/airmon.env")
UNIT_DIR = Path("/etc/systemd/system")
UNITS = ("airmon.service", "airmon-update.service", "airmon-update.path")
REQUEST = Path("/var/lib/airmon/update.request")
STATE = Path("/run/airmon-update/state.json")   # 所在目录归 root，由 airmon-update.service 建立


class UpdateError(Exception):
    pass


def version_key(v):
    return tuple(int(x) for x in v.split("."))


def _get(url, timeout, limit):
    req = urllib.request.Request(url, headers={"User-Agent": "airmon", "Accept": "application/vnd.github+json, */*"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        data = r.read(limit + 1)
    if len(data) > limit:
        raise UpdateError("文件过大")
    return data


def pick_release(releases):
    """从 GitHub 的发布列表里挑版本最高的服务器发布：{"version", "url", "sha256"}，没有则 None"""
    best = None
    for r in releases:
        m = TAG_RE.fullmatch(r.get("tag_name") or "")
        if not m or r.get("draft") or r.get("prerelease"):
            continue
        for a in r.get("assets") or []:
            if a.get("name") == ASSET and (best is None or version_key(m.group(1)) > version_key(best["version"])):
                digest = a.get("digest") or ""
                best = {"version": m.group(1), "url": a["browser_download_url"],
                        "sha256": digest[7:] if digest.startswith("sha256:") else ""}
    return best


def latest_release(repo, timeout=10):
    # 固件（vX.Y.Z）和服务器（server-vX.Y.Z）在同一个仓库里分别发布，所以要列出来挑，不能用 releases/latest
    return pick_release(json.loads(_get("https://api.github.com/repos/%s/releases?per_page=100" % repo, timeout, 8 << 20)))


def file_version(path):
    m = re.search(r'^VERSION = "(\d+\.\d+\.\d+)"', Path(path).read_text(encoding="utf-8"), re.M)
    if not m:
        raise UpdateError("读不出版本号")
    return m.group(1)


def unpack(data, dest, version):
    """解开发布包，返回里面的 server 目录"""
    pkg = Path(dest) / "pkg.tar.gz"
    pkg.write_bytes(data)
    root = Path(dest) / "pkg"
    try:
        with tarfile.open(str(pkg), "r:gz") as t:
            members = [m for m in t if m.isfile() or m.isdir()]
            for m in members:
                if m.name.startswith("/") or ".." in m.name.split("/"):
                    raise UpdateError("发布包内容不对")
            kw = {"filter": "data"} if hasattr(tarfile, "data_filter") else {}
            t.extractall(str(root), members=members, **kw)
        src = root / "server"
        if not (src / "deploy" / "install.sh").is_file() or file_version(src / "airmon_server.py") != version:
            raise UpdateError("发布包内容不对")
    except (tarfile.TarError, OSError, EOFError) as e:
        raise UpdateError("发布包解不开：%s" % e)
    return src


def write_state(state, version="", error=""):
    tmp = STATE.with_suffix(".tmp")
    tmp.write_text(json.dumps({"state": state, "version": version, "error": error, "at": int(time.time())},
                              ensure_ascii=False), encoding="utf-8")
    tmp.chmod(0o644)
    tmp.replace(STATE)


def backup(dest):
    shutil.copytree(str(APP_DIR), str(dest / "app"))
    for p in [UNIT_DIR / u for u in UNITS] + [CONF]:
        if p.exists():
            shutil.copy2(str(p), str(dest / p.name))


def restore(src):
    shutil.rmtree(str(APP_DIR))
    shutil.copytree(str(src / "app"), str(APP_DIR))
    for u in UNITS:
        if (src / u).exists():
            shutil.copy2(str(src / u), str(UNIT_DIR / u))
    CONF.write_bytes((src / CONF.name).read_bytes())   # 写回原文件，属主和权限不变
    subprocess.run(["systemctl", "daemon-reload"], check=True)
    subprocess.run(["systemctl", "restart", "airmon"], check=True)


def install(src, version):
    p = subprocess.run(["bash", str(src / "deploy" / "install.sh")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=180)
    out = p.stdout.decode("utf-8", "replace")
    print(out, end="", flush=True)
    if p.returncode != 0 or "airmon %s " % version not in out:
        lines = [s.replace("错误：", "", 1) for s in out.splitlines() if s.strip()]
        raise UpdateError(lines[-1] if lines else "安装脚本返回 %d" % p.returncode)


def update(repo):
    """返回现在的版本号"""
    current = file_version(APP_DIR / "airmon_server.py")
    rel = latest_release(repo, 20)
    if rel is None or version_key(rel["version"]) <= version_key(current):
        return current
    version = rel["version"]
    print("%s → %s" % (current, version), flush=True)
    write_state("running", version)
    try:
        data = _get(rel["url"], 60, MAX_ASSET)
        if rel["sha256"] and hashlib.sha256(data).hexdigest() != rel["sha256"]:
            raise UpdateError("下载的文件校验不符")
        with tempfile.TemporaryDirectory(prefix="airmon-update-") as tmp:
            tmp = Path(tmp)
            src = unpack(data, tmp, version)
            backup(tmp)
            try:
                install(src, version)
            except BaseException:   # 包括被 systemd 超时终止
                print("安装失败，换回 %s" % current, flush=True)
                restore(tmp)
                raise
    except Exception as e:
        raise UpdateError(str(e), version)
    return version


def main():
    signal.signal(signal.SIGTERM, lambda *_: sys.exit("更新超时"))
    write_state("running")
    try:
        REQUEST.unlink()
    except FileNotFoundError:
        pass
    try:
        version = update(os.environ.get("AIRMON_UPDATE_REPO", DEFAULT_REPO))
    except BaseException as e:
        write_state("failed", e.args[1] if isinstance(e, UpdateError) and len(e.args) > 1 else "",
                    str(e.args[0] if e.args else e)[:200])
        print("更新失败：%s" % (e.args[0] if e.args else e), file=sys.stderr)
        return 1
    write_state("ok", version)
    print("现在是 %s" % version)
    return 0


if __name__ == "__main__":
    sys.exit(main())
