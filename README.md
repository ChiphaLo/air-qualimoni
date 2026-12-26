# 室内空气监测仪

基于 ESP32-P4 和 5 寸触摸屏的室内空气监测仪：测 PM1.0 / PM2.5 / PM4.0 / PM10、CO₂、温湿度、VOC、NOx，在屏幕上显示数值和曲线，存到 TF 卡，并上传到自己的服务器，用网页查看和汇总。

硬件：osptek ESP32-P4 + ESP32-C5 开发板、5 寸 720×1280 MIPI 屏（TFT050BT231）、Sensirion SPS30 / SCD41 / SHT40 / SGP41。

![界面](firmware/docs/ui_pages.png)
![浅色主题](firmware/docs/ui_light.png)
![交互](firmware/docs/ui_interactions.png)
![过渡](firmware/docs/ui_transitions.png)
![网页](server/docs/web_light.png)

## 使用

1. **接线**：按 [接线表](hardware/generated/wiring_table.md) 和 [接线图](hardware/diagrams/) 连接。SPS30 的 SEL 必须在上电前接到 GND。
2. **烧录**：从 [Releases](https://github.com/ChiphaLo/air-qualimoni/releases/latest) 下载 `air-qualimoni-vX.Y.Z-usb.zip`，解压后在 PowerShell 里运行 `.\flash.ps1 -Port COMx`（先 `pip install "esptool<5"`）。其他系统直接用 esptool：

       esptool.py --chip esp32p4 -p /dev/ttyUSB0 -b 460800 write_flash 0x2000 bootloader.bin 0x10000 partition-table.bin 0x22000 ota_data_initial.bin 0x30000 firmware.bin

3. **联网**：在设备上打开 设置 → Wi-Fi。
4. **服务器（可选）**：在一台 Linux 上运行下面的命令，再把它给出的地址和令牌填到设备的 设置 → 服务器、令牌。不装服务器时设备照常显示和存卡。公网部署、HTTPS、网页密码等见 [server/README.md](server/README.md)。

       git clone https://github.com/ChiphaLo/air-qualimoni.git
       sudo bash air-qualimoni/server/deploy/install.sh --lan

5. **升级**：有新版本时，设备 → 固件 会提示，点“安装”即可；服务器有新版本时，网页右上角会出现更新按钮。

## 目录

| 路径 | 内容 |
|-|-|
| hardware/pinmap.yaml | 引脚、I²C 地址、屏幕参数、逐线接线的唯一来源 |
| hardware/diagrams/ | 整机接线图、传感器线束图、屏幕 30 Pin 对应图（PNG 600 dpi / PDF / SVG） |
| hardware/generated/ | 由 pinmap.yaml 生成：board_pins.h、sdkconfig.pins、接线表、pinmap.json |
| firmware/main/ | 固件入口、Wi-Fi/对时/上传、固件升级、设置存储、界面后端 |
| firmware/components/am_core/ | 采集调度、分钟聚合、空气质量分级、CSV 存储、上传（纯 C，与平台无关） |
| firmware/components/am_ui/ | LVGL 9 触摸界面（横屏 1280×720） |
| firmware/components/fbswap/ | 多帧缓冲记账与横竖坐标变换（纯 C） |
| firmware/docs/performance.md | 横屏显示链路、PPA 合成层、过渡效果与板上实测帧率 |
| firmware/components/board/ | 屏幕、触摸、背光、存储卡、传感器总线 |
| firmware/components/sensirion/ | Sensirion 官方驱动与气体指数算法 |
| firmware/sim/ | PC 模拟器：同一份 am_core + am_ui 跑在 Windows 窗口里；calib/ 为 PC→P4 渲染耗时标定 |
| firmware/tests/ | am_core 主机单元测试（带四颗传感器的假 I²C 总线） |
| firmware/tools/gen_fonts.py | 生成界面字体 |
| firmware/tools/flash.ps1、release.ps1 | USB 烧录、打包发布（服务器的发布脚本在 server/tools/release.ps1） |
| server/ | 数据服务器（Python 标准库 + SQLite）与查看网页：曲线与前期对比、多项汇总、走势、日内规律、分布、相关性、超标 / 反常 / 换气时段，见 server/README.md |
| server/deploy/ | 服务器安装脚本、systemd 服务、Caddy 配置 |

## 改线

只改 hardware/pinmap.yaml，然后：

    python hardware/tools/gen_pinmap.py     # 校验并生成 generated/（含固件用的 board_pins.h、sdkconfig.pins）
    python hardware/tools/draw_wiring.py    # 重画 diagrams/

校验会拦下：GPIO 重复占用、I²C 地址冲突、模块供电超范围、电源或 SDA/SCL 接错脚、SEL 未接地、漏线、排线两端针位不一致、改了 GPIO 没改线。依赖 PyYAML 与 matplotlib。board_pins.h 改动会自动参与编译；涉及 Wi-Fi 协处理器 SDIO 引脚时，要删掉 firmware/sdkconfig 再编译（sdkconfig.pins 只在生成 sdkconfig 时读入）。

## 固件

ESP-IDF v5.5（测试用 v5.5.5）。芯片按 ESP32-P4 v3.x 配置。

    cd firmware
    idf.py build
    idf.py -p COMx flash monitor

烧录用 firmware/tools/flash.ps1，它写引导程序、分区表、启动记录和应用，设置不丢。板载串口（CH343，J7）不能用时，S1 拨在 P4 一侧，有三条备用途径（第 1 条已在板上用过，后两条依据底板原理图 V1.5，尚未试过）：

1. 第二个 Type-C 口（J8，直连 P4 的 USB-OTG）：按住 BOOT（K2）再按一下 RST（K1），松开后电脑出现新的 COM 口，运行 `flash.ps1 -Port COMx -Manual`（约 3 分钟），完成后按一下 RST。直接用 esptool 时要加 `--no-stub`，也不要改波特率，否则 USB 会失去响应，得重新进下载模式。
2. USB 线直接接 J2 排针：D− → 33（GPIO24）、D+ → 34（GPIO25）、GND → 4，5 V 不接（板子另外供电）。这是芯片自带的 USB 串口，日志也从这里输出；运行 `flash.ps1 -Port COMx`。
3. 3.3 V 的 USB-TTL 模块：S1 改拨 C5 一侧（否则 CH343 会和模块争 GPIO38），TX → J2-19（GPIO38）、RX → J2-22（GPIO37）、GND → J2-4；J2-24（GPIO35）短接 GND 后重新上电，运行 `flash.ps1 -Port COMx -Manual`，完成后断开短接、S1 拨回并重新上电。

### 固件升级

在 设备 → 固件 里选一种。Release 里的 `firmware.bin` 是前三种共用的文件：

| 方式 | 做法 | 可装的版本 |
|-|-|-|
| 在线 | 设备联网 1 分钟后和之后每天各查一次本仓库的最新 Release，有新版本时“固件”一行会提示，由用户点“安装” | 只装比当前新的 |
| 存储卡 | 把 firmware.bin 放在卡的根目录，插好卡再开机，点“安装” | 任意 |
| 局域网 | 点“打开”，用同一网络里的电脑或手机浏览器打开屏幕上的地址，填六位验证码并选文件 | 任意 |
| USB | flash.ps1，设备起不来时也能用 | 任意 |

前三种写进没在运行的那个分区，整份镜像校验通过才切换并重启，中途断电、断网、拔卡都不影响正在用的固件。新固件第一次启动后运行满 1 分钟且界面能响应才算数，在那之前复位（崩溃重启或断电）就由引导程序退回原来的固件，升级面板里会写明退回过哪个版本。所以升级后的头 1 分钟不要断电。

在线升级直接从 github.com 下载，不经过数据服务器；所在网络连不上 GitHub 时用另外几种。局域网上传页只在升级面板开着时运行，10 分钟没人用会自动关闭，验证码错 10 次就锁住；它走的是不加密的 HTTP，请只在自己的网络里打开。镜像没有数字签名：拿到存储卡、验证码或仓库发布权限的人都能给设备装固件。

0.1.x 的分区表不同，要用 USB 烧一次才能用这些方式。partitions.csv 里 nvs 的位置不能动，分区表本身也不能通过前三种方式更改。C5 协处理器的固件不在升级范围内。

### 发布新版本

1. 改 firmware/CMakeLists.txt 的 PROJECT_VER（设备靠它和 Release 的标签判断新旧），提交并推送。
2. `idf.py build`。不要在 menuconfig 里预置 Wi-Fi 或令牌，镜像是公开的。
3. `.\tools\release.ps1 -Publish -NotesFile notes.md`：检查没有预置信息，打包并建立 vX.Y.Z 的 Release。

自己维护分支时，在 menuconfig → Air Monitor 里把更新仓库改成自己的。

依赖组件（esp_hosted 2.12.9、esp_wifi_remote、esp_lvgl_port、esp_lcd_jd9365、esp_lcd_touch、lvgl 9.4）首次编译时由组件管理器下载，版本锁在 dependencies.lock。

板上的 ESP32-C5 必须烧着厂家的 ESP-Hosted v2.12.9 从机固件（devboard-esp32p4c5_module 仓库 firmware/ESP32-C5_ESP-Hosted_v2.12.9_merged_0x0.bin，烧到 C5 的 0x0）。P4 端 esp_hosted 版本已与之对齐，不要单独升级。

可在 idf.py menuconfig → Air Monitor 里预置 Wi-Fi、上传地址和令牌（只在设备上第一次保存设置之前有效；同时填一个新的 AM_PROVISION_ID，则开机时强制写入一次，覆盖已保存的设置），以及 NTP 服务器、存储卡 IO 供电的 LDO 通道。

运行时：

- 采集任务每秒读一次传感器，每 20 秒出一条均值记录；内存保留 24 小时，插卡时写入 /sdcard/airmon/<年>/<年月日>.csv（UTC）。开机时把卡上最近 24 小时读回。联网后每 20 秒上传一次新记录，复用同一条 HTTPS 长连接（keep-alive），只在首次和断线后做 TLS 握手。
- SPS30 开始测量后先丢弃 30 秒读数。超出手册量程（1000 µg/m³）、自检报告风扇或激光异常、15 秒没有新数据，都标为“数据异常”、不再显示和上传，并每 60 秒重新启动一次测量，恢复后自动转为正常。量程以内突然跳高的读数先扣住 10 秒，持续下去才采用。
- 四颗传感器共用一条 I²C，任何一颗把线拉住都会让四颗一起失联。连续 3 秒一次通信都没成功时，固件重建总线并用手动时钟放开 SDA，之后每 10 秒重试；仍不通时设备页显示“总线故障”。只有一颗不应答时显示“通信故障”。线一直被短接或 SPS30 误入 UART 模式（上电时 SEL 没接到 GND）时软件无法恢复，要检查插头并重新上电。
- 板上没有 RTC 电池。开机先用上次保存的时间估计，联网对时之后才写卡和上传；对时前记下的数据会被修正时间后补写。
- 上传协议见 firmware/components/am_core/include/am_upload.h，服务器端实现在 server/：每批最多 60 条记录 POST JSON，Bearer 令牌，2xx 才前移游标；失败按 30 s 起翻倍退避，最长 30 min。断网期间的积压从存储卡补传。
- 设置存在 NVS；Wi-Fi 密码只存这一份，不交给 Wi-Fi 库另存。
- 界面主题在 设置 → 主题 里选：深色、浅色、自动（对时后按本地时间 7:00–19:00 用浅色；自动切换只在 10 秒无人操作或息屏时进行）。切换时整套界面按新配色重建，停留在原来的页面。
- CO₂ 校准在 设置 → CO₂ 校准：把设备放在室外或通风良好处 3 分钟以上，读数稳定后按“校准为 430 ppm”。固件对 SCD41 做一次强制校准（FRC：停止测量 → 校准 → 重新测量），SCD41 须已连续测量 3 分钟，不足时按钮显示剩余时间；之后还要读数稳定：最近 3 分钟里头 1 分钟和末 1 分钟的均值相差不超过 10 ppm、SCD41 温度相差不超过 0.5 °C，否则按钮显示“等待读数稳定”。刚从室内拿到室外时壳内空气要几分钟才换完、温度也在降，这时校准会把还在下滑的读数当成 430，之后读数会掉到 300 多；一般要在室外放 5–10 分钟按钮才会亮。校准后读数不会立刻变成 430：SCD41 的响应时间 τ63 约 60 s，修正量要 2–3 分钟才完全体现，这段时间面板留着，按钮显示“读数过渡中”倒计时。校准结果由 SCD41 存在自己的 EEPROM 里，掉电保留，与存储卡、NVS 无关。SCD41 的自动校准（ASC）出厂是开的，固件开机时读一次，若开着就关掉并写进传感器 EEPROM（只在需要时写，不会每次开机都写），之后只剩手动校准，430 ppm 基线不会再被拉向 400 ppm。长期漂移只能靠手动校准修正，建议每隔几个月到室外重校一次。

屏幕横放：面板原生是竖屏 720×1280，界面按 1280×720 绘制，由 PPA 旋转 90° 写入三块帧缓冲之一（防撕裂）。换页、拖动、面板这类整屏过渡由 PPA 直接合成页面纹理，板上实测约 50–54 fps。方向由 hardware/pinmap.yaml 的 display.mount.rotate_ccw 决定（90 或 270），触摸坐标自动跟随。menuconfig → Air Monitor → Display 可调帧缓冲块数、绘制缓冲行数、合成层、帧率日志，并可打开开机动画基准（AM_UI_BENCH）。PSRAM 默认跑 250 MHz（需要 P4 rev ≥ 3）。详见 firmware/docs/performance.md。

分区：引导程序超过 24 KB，分区表放在 0x10000；两个应用分区各 6 MB，当前固件约 2.5 MB。

## PC 模拟器

需要 mingw-w64 gcc 与 make。

    cd firmware/sim
    git clone --depth 1 -b v9.4.0 https://github.com/lvgl/lvgl.git lvgl
    make -j8
    make run      # 打开窗口，鼠标当手指
    make shots    # 无窗口跑触摸脚本，截图到 build/shots，做界面检查和显示链路（帧缓冲/旋转/帧消隐）比对
    make VARIANT=bench BUILD=build-bench
    build-bench/am_sim.exe --bench --k 137 --k2 82 --ppa 35   # 单线程动画基准，按标定系数换算到 P4

模拟器里只有 Wi-Fi、HTTP 和背光是假的；采集、聚合、存储、上传逻辑与界面都和固件是同一份代码。

## 主机测试

    cd firmware/tests
    make

## 字体

界面只收录实际用到的汉字。改了界面文字后重新生成：

    python firmware/tools/gen_fonts.py --lvgl <lvgl 源码目录>

## 依据

- 底板 V1.5 原理图、核心板引脚定义与 C5↔P4 内部连接图：osptek/devboard-esp32p4c5_module、osptek/esp32-p4c5-core-board
- TFT050BT231 转接板原理图、YDP500BT004-V1 规格书第 5 页、厂家 JD9365 / CHSC5432 例程：osptek/display-tft-5inch-720x1280
- SCD41 红板 v2.2、SHT40 红板 v2.1 原理图：LaskaKit/SCD41-CO2-Sensor、LaskaKit/Temp-HumSensor-SHTxx
- SCD4x 数据手册 v1.1：供电 2.4–5.5 V、峰值 205 mA、VIH = 0.7·VDD、I²C 最高 100 kHz
- SY7200A 产品资料（Silergy）：EN/PWM 调光 20 kHz~1 MHz

## 许可

本项目以 [GPL-3.0](LICENSE) 发布，下列第三方内容沿用各自的许可：

| 内容 | 许可 |
|-|-|
| firmware/components/sensirion/：Sensirion 官方驱动与气体指数算法 | BSD-3-Clause，见该目录的 licenses/ |
| firmware/components/esp_lcd_touch_chsc5432/、board/jd9365_init_cmds.h：屏幕厂家例程 | 前者 Apache-2.0；后者原文件未注明 |
| firmware/components/am_ui/src/fonts/：由 Noto Sans SC、Montserrat、Font Awesome 5 Free 转成的点阵字体 | SIL OFL 1.1 |
| 编译时下载的组件：LVGL（MIT）、ESP-IDF 与 Espressif 组件（Apache-2.0 为主） | 见各组件 |
