# 数据服务器与查看网页

只用 Python 标准库（3.8+），没有别的依赖，数据存在 SQLite 里。设备每 20 秒出一条均值记录并 POST 上来，网页按设备、时间段画曲线，并把这段时间的多项数据汇总成表格和图。

![浅色](docs/web_light.png)
![深色](docs/web_dark.png)

## 网页

- **当前值**：综合分级，PM2.5、PM10、CO₂、VOC、NOx 各占一圈（越满越好），另有 9 项读数，各带分级文字。
- **指标与时间范围**：一直停在页面顶端，往下翻也能直接换。两侧箭头往前、往后挪一个时间段；换过的范围记在浏览历史里，可以用浏览器的后退。
- **曲线**：1 小时 / 24 小时 / 7 天 / 30 天 / 自定义，按段给出平均和最低–最高范围；1 小时内是 20 秒一个点的原始数据。
  - 鼠标横向拖动框选一段放大，“返回”回到原来的范围；键盘左右键逐点查看。
  - 对比前期：叠加往前推整天数的同一段时间（24 小时以内比前一天，7 天比前 7 天），钟点对齐。
  - 平滑：高斯加权的滑动平均，不跨越断网的空白；原曲线以浅色保留。
- **汇总**（跟随曲线选的时间段）：
  - 综合分级占比：每条记录取 PM2.5、PM10、CO₂、VOC、NOx 里最差的一级，按记录时长统计各级时长；旁边是数据完整度。
  - 指标表：每项的平均、较前期的变化、走势、中位数、P95、最低、最高（悬停或点按看出现时刻）和分级占比。点一行切换指标。
  - 一天里的规律：各钟点的中位数和多数日子（P25–P75）的范围，工作日与周末分开。
  - 数值分布：各数值区间占了多少时间，颜色是分级。
  - 每小时热力图：所选指标按 日 × 钟点 的小时平均，最下面一行是各钟点的平均。
  - 相关性：各项两两之间的系数（按小时平均计算）。点一格看散点，以及错开几小时后是否更强。
  - 每日平均：每天各项的平均，颜色表示分级，数据不足四分之三的日子变淡。点一天，曲线切到那一天。
  - 时段：点一条，曲线切到那一段。
    - 超标：PM2.5、PM10、CO₂、VOC、NOx 连续处于“较差”及以上。
    - 反常：与近几周同一时刻相比明显偏高或偏低，不一定超标。
    - 换气：按 CO₂ 下降的快慢估算每小时换几次气，屋里有人时偏低。
  - 热力图和每日平均可以导出成每小时、每日平均的 CSV；右上角的按钮导出原始记录。
- 深色 / 浅色跟随系统，也可手动切换；手机上单列显示。

分级阈值与设备一致（firmware/components/am_core/src/am_level.c）。

## 试用

    python airmon_server.py --token test123
    python tools/fake_device.py --token test123 --days 7      # 没有硬件时，用假数据填一周

浏览器打开 http://127.0.0.1:8080/ 。设备上在 设置 → 服务器 填 http://<电脑的局域网 IP>:8080/api/v1/ingest，令牌填 test123。电脑防火墙要放行 8080 端口。

## 参数

| 参数 | 环境变量 | 说明 |
|-|-|-|
| --token | AIRMON_TOKENS（逗号分隔） | 设备上传令牌，可设多个。不设则任何人都能写入 |
| --view-password | AIRMON_VIEW_PASSWORD | 查看网页的密码（浏览器弹框，用户名随便填）。不设则网页公开 |
| --host / --port | AIRMON_HOST / AIRMON_PORT | 默认 0.0.0.0:8080 |
| --db | AIRMON_DB | 数据库文件，默认 ./airmon.db |
| --keep-days | AIRMON_KEEP_DAYS | 只保留最近多少天，默认永久。一台设备一年约 52 万条、几十 MB |
| --trust-proxy | | 放在反向代理后面时，按 X-Forwarded-For 记录设备地址 |
| | AIRMON_UPDATE_REPO | 从哪个 GitHub 仓库更新服务器，默认 ChiphaLo/air-qualimoni；留空则关闭网页更新 |

## 安装

适用于使用 systemd 的 Linux（Debian、Ubuntu 等），需要 Python 3.8 以上，不用装别的依赖：

    git clone https://github.com/ChiphaLo/air-qualimoni.git
    cd air-qualimoni
    sudo bash server/deploy/install.sh --lan     # 局域网里用：设备直接用 HTTP 上传
    sudo bash server/deploy/install.sh           # 放在公网：只监听本机，再按下一节配置 HTTPS

端口默认 8080，用 `--port` 改。脚本会建立 airmon 用户和同名的 systemd 服务，第一次安装时生成访问令牌并显示出来，把地址和令牌填到设备的 设置 → 服务器、令牌。

| 位置 | 内容 |
|-|-|
| /opt/airmon | 程序和网页 |
| /var/lib/airmon/airmon.db | 数据 |
| /etc/airmon/airmon.env | 监听地址、端口、令牌，可加网页密码等（见“参数”），改完 `systemctl restart airmon` |

**升级**：有新版本时，网页右上角会出现“更新到 X.Y.Z”，点一下就会下载、安装并重启服务，几秒后网页自动刷新。数据、令牌和设置都保留；新版本装不上或起不来时自动换回原来的版本。点网页底部的版本号可以立即检查。

没设网页密码时，第一次点更新要输入访问令牌（即设备上填的那个，在 airmon.env 里），之后这个浏览器会记住。

不用网页时，`systemctl start airmon-update` 效果相同，`journalctl -u airmon-update` 看记录；也可以 `git pull` 后再运行一次安装脚本。0.4.0 及更早的版本没有这个功能，要先用安装脚本升级一次。更新时以 root 运行 Release 里的安装脚本，所以能往该仓库发布的人就能控制这台服务器。

**备份**：`python3 -c "import sqlite3; sqlite3.connect('/var/lib/airmon/airmon.db').backup(sqlite3.connect('backup.db'))"`，不用停服务。

**卸载**：

    systemctl disable --now airmon airmon-update.path
    rm -r /etc/systemd/system/airmon.service /etc/systemd/system/airmon-update.* /opt/airmon /etc/airmon
    rm -r /var/lib/airmon      # 连同全部数据
    userdel airmon

### HTTPS

在公网上要用 HTTPS，否则令牌是明文传输的。装好 [Caddy](https://caddyserver.com/docs/install)，把域名解析到这台服务器，在 /etc/caddy/Caddyfile 里加上（即 deploy/Caddyfile，换成自己的域名和端口），然后 `systemctl reload caddy`，证书会自动申请：

    air.example.com {
    	encode gzip
    	reverse_proxy 127.0.0.1:8080
    }

设备的服务器地址填 `https://air.example.com/api/v1/ingest`。固件用 ESP-IDF 自带的根证书包校验证书，Let's Encrypt 等公共证书直接可用，自签名证书不行。

网页默认任何人都能看，也能改设备的显示名称。放在公网上建议在 airmon.env 里加一行 `AIRMON_VIEW_PASSWORD=...`。

## 接口

| 方法 | 地址 | 说明 |
|-|-|-|
| POST | /api/v1/ingest | 设备上传，格式见 firmware/components/am_core/include/am_upload.h |
| GET | /api/v1/devices | 设备列表，含最新一条记录 |
| GET | /api/v1/series?device=&from=&to=&points=&tz= | 按段聚合的平均 / 最低 / 最高，时间为 Unix 秒；tz 同下，段的边界按它对齐 |
| GET | /api/v1/summary?device=&from=&to=&tz= | 时间段汇总，tz 为相对 UTC 的分钟数（东八区 480），按它切“日”和“钟点”，取整到 15 分钟 |
| GET | /api/v1/export.csv?device=&from=&to= | 原始记录，列与设备存储卡上的 CSV 相同；加 step=3600 或 86400（配合 tz）改为每小时、每日平均 |
| POST | /api/v1/devices/<id> | 改显示名称，{"name": "客厅"} |
| GET | /api/v1/update?check= | 服务器版本、有无新版本、更新进度；check=1 立即检查 |
| POST | /api/v1/update | 开始更新。设了网页密码时用网页密码，否则用 Bearer 令牌；要求 Content-Type: application/json |
| GET | /healthz | 存活检查 |

/api/v1/summary 返回：

| 字段 | 内容 |
|-|-|
| n / covered / expected | 实有记录数 / 记录覆盖的分钟数 / 应有分钟数（从设备第一条记录或时间段起点算到现在） |
| overall.levels | 综合分级各级分钟数（按每条记录的时长累加）：[缺测, 优, 良, 较差, 很差] |
| metrics.<项> | n、avg、min、max、std、p5、p25、p50、p75、p95、min_ts、max_ts、levels（温湿度三级，其余四级） |
| metrics.<项>.trend | 走势：slope（每天变化）、p（显著性）、n（用到的天数）；完整的日子不足 7 天为 null |
| metrics.<项>.dist | 分布：lo、step、w（各箱分钟数），两端的箱并入了更远的值 |
| prev | 前期：from / to / days、各项 avg 和 over（较差及以上占比 %）；前期数据不到本期一半为 null |
| daily | 每日一条：start（当地零点）、n、covered（分钟）、avg / min / max |
| hours.<项> | 0–23 点各钟点的平均 |
| heat | 逐小时平均 {ts, avg}，时间段超过 62 天时为 null |
| profile.<项> | all / work / rest 各 24 个钟点的 mid、lo（P25）、hi（P75）和天数；不足 3 天为 null。周末只按星期几分 |
| corr | {keys, r, rs, lag}：两两皮尔逊、斯皮尔曼系数，按小时平均计算；lag 为错开几小时后明显更强时的 [小时, 系数]，正数表示列比行晚；不足 6 小时为 null |
| episodes / episodes_total | 超标时段（按时长取前 20 段，按开始时间倒序）/ 总段数 |
| anomalies / anomalies_total | 反常时段（按程度取前 20 段，按开始时间倒序）/ 总段数；usual 是平时的水平 |
| ventilation | 换气：median、total、items（起止、ppm、ach 次/小时、r2），只看时间段里最近 31 天；没有合适的下降段为 null |

### 计算方法

- 平均、标准差、分位数都按记录时长加权，一分钟一条的旧数据和 20 秒一条的新数据混在一起也不偏。分位数按显示精度分格统计（PM 0.1、CO₂ 1 ppm……）。
- 走势用每日平均：斜率是 Theil–Sen 中位数斜率，是否显著用 Mann–Kendall 检验并修正前后两天的自相关。
- 超标时段在回落到阈值的九成以下时结束，在九成与阈值之间停留超过 30 分钟也结束，免得在阈值附近抖动时碎成很多段；时长只累计真正超标的部分。
- 反常时段以前三周、后两周同一时刻前后的中位数为平时水平，偏离超过 4 倍正常起伏（MAD）才算，至少要有 5 天数据。
- 换气次数假设室外为 430 ppm，对 CO₂ 高出室外的部分取对数拟合直线，只取高出部分降掉三成以上、R² ≥ 0.9 的段。

### 预聚合

数据库里的 rollup（每 15 分钟一行）和 histo（每天的数值分布）由 records 算出，汇总和长时间段的曲线从它们取，只有头尾零头读原始记录。补传、重发、清理、直接改库都会由触发器登记，用到时重算。升级后第一次启动在后台处理已有的历史，期间照常收数据、看网页。

合成数据，20 秒一条，云端容器里实测（秒）：

| 时间段 | 0.5.0 | 0.6.0 |
|-|-|-|
| 7 天汇总 | 0.40 | 0.10 |
| 30 天汇总 | 1.8 | 0.30 |
| 400 天汇总（171 万条） | 26 | 2.5 |
| 400 天曲线 | 3.4 | 0.3 |

代价是 400 天的数据库从 185 MB 增到 229 MB，第一次启动的后台处理约 20 秒。汇总结果另按“设备、时间段、时区”缓存，设备有新数据时作废。

上传的处理规则：

- 同一设备同一时刻重复上传会覆盖，不会重复计数（设备没收到应答时会重发）。
- 单条记录有问题（时间早于 2020 年或在未来、字段不是数）只跳过这一条，整批仍返回 200，免得设备卡在一批坏数据上反复重试。
- 超出传感器量程的数值存为缺测。

## 测试

    python -m unittest discover -s tests

其中一项会用 gcc 编译固件里的 am_upload.c，拿它生成的请求体来测试，确认两边对协议的理解一致；没有 gcc 时跳过。tests/test_analysis.py 用答案已知的数据核对各种统计方法，并把预聚合的结果与逐条直接计算的对照。

## 发布新版本

改 airmon_server.py 里的 VERSION，提交并推送，再运行 `tools/release.ps1 -Publish`。服务器的 Release 标签是 server-vX.Y.Z，和固件的 vX.Y.Z 分开。
