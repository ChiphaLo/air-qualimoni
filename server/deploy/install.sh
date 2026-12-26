#!/usr/bin/env bash
# 安装或升级数据服务器（使用 systemd 的 Linux，如 Debian、Ubuntu）。在仓库里运行：
#
#   sudo bash server/deploy/install.sh                 只监听本机 8080，由 Caddy 等反向代理对外提供 HTTPS
#   sudo bash server/deploy/install.sh --lan           监听所有网卡，局域网里的设备直接用 HTTP 上传
#   sudo bash server/deploy/install.sh --port 9000     换端口
#
# 重复运行就是升级：只换程序，数据库、令牌和设置都保留。
set -euo pipefail

src=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
conf=/etc/airmon/airmon.env
host='' port=''

die() {
    echo "错误：$*" >&2
    exit 1
}

while [ $# -gt 0 ]; do
    case $1 in
    --lan) host=0.0.0.0 ;;
    --port)
        port=${2:-}
        [[ $port =~ ^[0-9]+$ ]] || die "--port 后面要写端口号"
        shift
        ;;
    *) die "不认识的参数 $1" ;;
    esac
    shift
done

[ "$(id -u)" = 0 ] || die "请用 sudo 运行"
command -v systemctl >/dev/null || die "这个脚本需要 systemd"
python3 -c 'import sys; sys.exit(sys.version_info < (3, 8))' || die "需要 Python 3.8 或更新的版本"

id airmon >/dev/null 2>&1 ||
    useradd --system --user-group --home-dir /var/lib/airmon --shell /usr/sbin/nologin airmon
install -d -m 755 /opt/airmon /opt/airmon/web
install -m 644 "$src/airmon_server.py" "$src/airmon_analysis.py" "$src/airmon_update.py" /opt/airmon/
install -m 644 "$src"/web/* /opt/airmon/web/
install -d -o airmon -g airmon -m 750 /var/lib/airmon
install -d -o root -g airmon -m 750 /etc/airmon

# 设置里已有这一项就改，没有就加
set_conf() {
    if grep -q "^$1=" "$conf"; then
        sed -i "s|^$1=.*|$1=$2|" "$conf"
    else
        echo "$1=$2" >>"$conf"
    fi
}

new=0
if [ ! -f "$conf" ]; then
    new=1
    install -o root -g airmon -m 640 /dev/null "$conf"
    set_conf AIRMON_HOST 127.0.0.1
    set_conf AIRMON_PORT 8080
    set_conf AIRMON_TOKENS "$(python3 -c 'import secrets; print(secrets.token_urlsafe(24))')"
fi
[ -z "$host" ] || set_conf AIRMON_HOST "$host"
[ -z "$port" ] || set_conf AIRMON_PORT "$port"

install -m 644 "$src"/deploy/airmon{,-update}.service "$src/deploy/airmon-update.path" /etc/systemd/system/
systemctl daemon-reload
systemctl enable airmon >/dev/null 2>&1
systemctl enable --now airmon-update.path >/dev/null 2>&1
systemctl restart airmon

get() { sed -n "s/^$1=//p" "$conf"; }
port=$(get AIRMON_PORT)
port=${port:-8080}
for _ in $(seq 20); do
    ver=$(python3 - "$port" <<'EOF' 2>/dev/null || true
import json, sys, urllib.request
print(json.load(urllib.request.urlopen("http://127.0.0.1:%s/healthz" % sys.argv[1], timeout=2))["version"])
EOF
    )
    [ -z "$ver" ] || break
    sleep 0.5
done
[ -n "$ver" ] || die "服务没有正常启动，请看 journalctl -u airmon"

echo "airmon $ver 已在端口 $port 运行"
if [ "$(get AIRMON_HOST)" = 127.0.0.1 ]; then
    echo "只监听本机。对外提供 HTTPS 的做法见 server/README.md 的「HTTPS」一节"
else
    echo "网页：http://$(hostname -I | awk '{print $1}'):$port/"
    echo "设备的服务器地址：http://$(hostname -I | awk '{print $1}'):$port/api/v1/ingest"
fi
if [ $new = 1 ]; then
    echo "设备的访问令牌：$(get AIRMON_TOKENS)"
fi
echo "设置文件：$conf（改完后 systemctl restart airmon）"
