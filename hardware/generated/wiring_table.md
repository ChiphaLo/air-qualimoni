# 接线表

硬件版本 proto-1，2026-11-16。由 `pinmap.yaml` 生成。未经实物验证。

- 主板：OSPTEK ESP32-P4C5-Module 底板 V1.5（ESP32-P4 v3.x + ESP32-C5）
- 屏幕：YDP500BT004-V1（5 英寸 720×1280，JD9365 + CHSC5432）
- 转接板：TFT050BT231 转接板 V1.0

## 1 传感器线束（23 根）

| 线号 | 起点 | 终点 | 网络 | 电压 | 线色 | 线型 | 备注 |
|-|-|-|-|-|-|-|-|
| A1 | MB.J4-2（VIN_5V） | BRK.P1-1（VIN_5V） | VIN_5V | 5 V | 红 | 杜邦母-母 |  |
| A2 | MB.J4-4（GND） | BRK.P1-2（GND） | GND | 0 V | 黑 | 杜邦母-母 |  |
| A3 | MB.J4-3（GND） | BRK.P1-3（GND） | GND | 0 V | 黑 | 杜邦母-母 |  |
| A4 | MB.J4-6（+3V3） | BRK.P1-4（+3V3） | +3V3 | 3.3 V | 橙 | 杜邦母-母 |  |
| A5 | MB.J4-18（GPIO1） | BRK.P1-5（SDA） | SDA | 3.3 V 逻辑 | 蓝 | 杜邦母-母 |  |
| A6 | MB.J4-19（GPIO2） | BRK.P1-6（SCL） | SCL | 3.3 V 逻辑 | 黄 | 杜邦母-母 |  |
| B1 | BRK.P2-1（VIN_5V） | SPS30.CN-1（VDD） | VIN_5V | 5 V | 按实物 | ZHR-5 成品线 |  |
| B2 | BRK.P2-2（SDA） | SPS30.CN-2（SDA） | SDA | 3.3 V 逻辑 | 按实物 | ZHR-5 成品线 |  |
| B3 | BRK.P2-3（SCL） | SPS30.CN-3（SCL） | SCL | 3.3 V 逻辑 | 按实物 | ZHR-5 成品线 |  |
| B4 | BRK.P2-4（GND） | SPS30.CN-4（SEL） | GND | 0 V | 按实物 | ZHR-5 成品线 | SEL 接地 = I²C 模式，必须在上电前接好 |
| B5 | BRK.P2-5（GND） | SPS30.CN-5（GND） | GND | 0 V | 按实物 | ZHR-5 成品线 |  |
| C1 | BRK.P3-1（SDA） | SCD41.JP-1（SDA） | SDA | 3.3 V 逻辑 | 蓝 | 杜邦母-母 |  |
| C2 | BRK.P3-2（SCL） | SCD41.JP-2（SCL） | SCL | 3.3 V 逻辑 | 黄 | 杜邦母-母 |  |
| C3 | BRK.P3-3（GND） | SCD41.JP-3（GND） | GND | 0 V | 黑 | 杜邦母-母 |  |
| C4 | BRK.P3-4（+3V3） | SCD41.JP-4（VCC） | +3V3 | 3.3 V | 橙 | 杜邦母-母 |  |
| D1 | BRK.P4-1（SDA） | SHT40.JP-1（SDA） | SDA | 3.3 V 逻辑 | 蓝 | 杜邦母-母 |  |
| D2 | BRK.P4-2（SCL） | SHT40.JP-2（SCL） | SCL | 3.3 V 逻辑 | 黄 | 杜邦母-母 |  |
| D3 | BRK.P4-3（GND） | SHT40.JP-3（GND） | GND | 0 V | 黑 | 杜邦母-母 |  |
| D4 | BRK.P4-4（+3V3） | SHT40.JP-4（VCC） | +3V3 | 3.3 V | 橙 | 杜邦母-母 |  |
| E1 | BRK.P5-1（+3V3） | SGP41.H-1（VIN） | +3V3 | 3.3 V | 橙 | 杜邦母-母 |  |
| E2 | BRK.P5-2（GND） | SGP41.H-2（GND） | GND | 0 V | 黑 | 杜邦母-母 |  |
| E3 | BRK.P5-3（SCL） | SGP41.H-3（SCL） | SCL | 3.3 V 逻辑 | 黄 | 杜邦母-母 |  |
| E4 | BRK.P5-4（SDA） | SGP41.H-4（SDA） | SDA | 3.3 V 逻辑 | 蓝 | 杜邦母-母 |  |

MB = 主板，BRK = 分线板。J4 以方形焊盘为 1 脚，并以板上丝印（5V / GND / 3V3 / IO1 / IO2）复核。

## 2 分线板内部连通

| 网络 | 焊在一起的针 |
|-|-|
| VIN_5V | P1-1、P2-1 |
| GND | P1-2、P1-3、P2-4、P2-5、P3-3、P4-3、P5-2 |
| +3V3 | P1-4、P3-4、P4-4、P5-1 |
| SDA | P1-5、P2-2、P3-1、P4-1、P5-4 |
| SCL | P1-6、P2-3、P3-2、P4-2、P5-3 |

| 位号 | 规格 | 跨接 | 默认 | 说明 |
|-|-|-|-|-|
| C1 | 10 µF ≥6.3 V | +3V3 ↔ GND | 焊 | SCD41 峰值电流 205 mA，就近储能 |
| C2 | 10 µF ≥10 V | VIN_5V ↔ GND | 焊 | SPS30 风扇启动 |
| R1 | 4.7 kΩ | SDA ↔ +3V3 | 不焊 | 仅当实测总线无上拉时补焊 |
| R2 | 4.7 kΩ | SCL ↔ +3V3 | 不焊 | 同上 |

各排针针序：
- 分线板 P1（主板侧 1×6）：1-VIN_5V / 2-GND / 3-GND / 4-+3V3 / 5-SDA / 6-SCL
- 分线板 P2（SPS30 1×5）：1-VIN_5V / 2-SDA / 3-SCL / 4-GND / 5-GND
- 分线板 P3（SCD41 1×4）：1-SDA / 2-SCL / 3-GND / 4-+3V3
- 分线板 P4（SHT40 1×4）：1-SDA / 2-SCL / 3-GND / 4-+3V3
- 分线板 P5（SGP41 1×4）：1-+3V3 / 2-GND / 3-SCL / 4-SDA

## 3 屏幕链路（逐脚）

主板 J3 —F1 排线（同号直连）→ 转接板 J1 → 转接板 LCD1 —F2（屏幕尾排）→ 屏幕。

| 屏幕脚 | 屏幕针名 | 网络 | 转接板 J1 / 主板 J3 脚 | 主板侧来源 |
|-|-|-|-|-|
| 1 | TP-GND | GND | 9、12、15、18、21、24 | GND |
| 2 | CTP_SCL | TP_SCL | 27 | GPIO8 |
| 3 | CTP_SDA | TP_SDA | 26 | GPIO7 |
| 4 | CTP_INT | TP_INT | 25 | GPIO21 |
| 5 | CTP_RST | TP_RST | 28 | GPIO6 |
| 6 | CTP_VDD | +3V3 | 4、5、29、30 | 主板 +3V3 |
| 7 | GND | GND | 9、12、15、18、21、24 | GND |
| 8 | LEDA | VLED+ | 1 | SY7200 升压恒流输出（约 18 V） |
| 9 | LEDA | VLED+ | 1 | SY7200 升压恒流输出（约 18 V） |
| 10 | LEDK | VLED- | 2、3 | SY7200 恒流回路（40 mA，不可接地） |
| 11 | LEDK | VLED- | 2、3 | SY7200 恒流回路（40 mA，不可接地） |
| 12 | TE | LCD_TE | 7 | GPIO4 |
| 13 | RESET | LCD_RST | 6 | GPIO5 |
| 14 | ID | NC | — | 悬空 |
| 15 | GND | GND | 9、12、15、18、21、24 | GND |
| 16 | VCC18 | +3V3 | 4、5、29、30 | 主板 +3V3 |
| 17 | VCC28 | +3V3 | 4、5、29、30 | 主板 +3V3 |
| 18 | GND | GND | 9、12、15、18、21、24 | GND |
| 19 | GND | GND | 9、12、15、18、21、24 | GND |
| 20 | D2N | D2_TERM | — | 转接板 10 kΩ 下拉到 GND |
| 21 | D2P | D2_TERM | — | 转接板 10 kΩ 下拉到 GND |
| 22 | GND | GND | 9、12、15、18、21、24 | GND |
| 23 | D1N | DSI_D1_N | 14 | P4 MIPI-DSI PHY 专用脚 |
| 24 | D1P | DSI_D1_P | 13 | P4 MIPI-DSI PHY 专用脚 |
| 25 | GND | GND | 9、12、15、18、21、24 | GND |
| 26 | D0N | DSI_D0_N | 11 | P4 MIPI-DSI PHY 专用脚 |
| 27 | D0P | DSI_D0_P | 10 | P4 MIPI-DSI PHY 专用脚 |
| 28 | GND | GND | 9、12、15、18、21、24 | GND |
| 29 | CLKN | DSI_CLK_N | 17 | P4 MIPI-DSI PHY 专用脚 |
| 30 | CLKP | DSI_CLK_P | 16 | P4 MIPI-DSI PHY 专用脚 |

J3 / J1 的 8、19、20、22、23 脚悬空。转接板被动件：
- R1/R2/R3 10 kΩ：TP_SCL / TP_SDA / TP_INT 上拉到 +3V3
- R4 10 kΩ + C1 0.1 µF：TP_RST 上电复位 RC
- R5 10 kΩ + C5 0.1 µF：LCD_RST 上电复位 RC
- R6/R7 10 kΩ：屏幕 D2N/D2P 下拉到 GND（只用 2 Lane）
- C2/C3/C4/C6：+3V3 去耦

| 排线 | 两端 | 规格 | 说明 |
|-|-|-|-|
| F1 | MB.J3 ↔ ADP.J1 | 30P 0.5 mm | 厂家配套 FPC；同向/反向与接触面向厂家确认 |
| F2 | ADP.LCD1 ↔ LCD.FPC | 30P 0.5 mm | 屏幕自带尾排直接插入 LCD1 |

## 4 其余连接

| 编号 | 从 | 到 | 说明 |
|-|-|-|-|
| G1 | 5 V / 3 A USB-C 电源 | 主板 USB TO TTL Type-C 口 | 开发期同时作烧录与日志口；两个 Type-C 经理想二极管汇到 VIN_5V，只接一路 |
| G2 | C5 双频天线 | 核心板 IPEX-1 座 | 远离 DSI 排线与 SPS30 金属壳 |
| G3 | microSD 卡 | 主板背面 TF 卡槽 | 历史数据落盘用，可后装 |

## 5 GPIO 分配

| 信号 | GPIO | 固件使用 | 走线 | 说明 |
|-|-|-|-|-|
| SENSOR_I2C_SDA | 1 | 是 | J4-18 → 分线板 P1-5 | 开漏；LP_GPIO1/XTAL_32K_P，不启用外部 32k 晶振 |
| SENSOR_I2C_SCL | 2 | 是 | J4-19 → 分线板 P1-6 | 开漏；MTCK，不使用引脚 JTAG |
| LCD_TE | 4 | 不驱动 | J3-7 → LCD-12 | 撕裂同步输入；DSI 视频模式不需要 |
| LCD_RST | 5 | 是 | J3-6 → LCD-13 | 低有效；主板 R53/C14 + 转接板 R5/C5 上拉 RC。厂家例程未驱动（-1） |
| TOUCH_RST | 6 | 不驱动 | J3-28 → LCD-5 | 核心板内同时连 C5 GPIO2（ESP-Hosted 主机唤醒线）；靠转接板 R4/C1 上电复位，固件不驱动 |
| TOUCH_I2C_SDA | 7 | 是 | J3-26 → LCD-3 | 与板载 ES8311、CSI 电平转换共用 |
| TOUCH_I2C_SCL | 8 | 是 | J3-27 → LCD-2 | 同上 |
| C5_SDIO_D0 | 14 | 是 | 核心板内 → C5 GPIO8 |  |
| C5_SDIO_D1 | 15 | 是 | 核心板内 → C5 GPIO7 |  |
| C5_SDIO_D2 | 16 | 是 | 核心板内 → C5 GPIO14 |  |
| C5_SDIO_D3 | 17 | 是 | 核心板内 → C5 GPIO13 |  |
| C5_SDIO_CLK | 18 | 是 | 核心板内 → C5 GPIO9 |  |
| C5_SDIO_CMD | 19 | 是 | 核心板内 → C5 GPIO10 |  |
| LCD_BL_PWM | 20 | 是 | SY7200 EN（板内） | 高有效；R1 10k 上拉，上电即亮，固件需尽早拉低 |
| TOUCH_INT | 21 | 是 | J3-25 → LCD-4 | 低有效；转接板 R3 10k 上拉 |
| BOOT_KEY | 35 | 不驱动 | BOOT 按键 | 启动 strapping，运行期可读作按键 |
| UART0_TX | 37 | 是 | CH343P（开关拨 P4） |  |
| UART0_RX | 38 | 是 | CH343P（开关拨 P4） |  |
| SD_D0 | 39 | 是 | TF 卡槽 | 板载 10k 上拉 |
| SD_D1 | 40 | 是 | TF 卡槽 | 板载 10k 上拉 |
| SD_D2 | 41 | 是 | TF 卡槽 | 板载 10k 上拉 |
| SD_D3 | 42 | 是 | TF 卡槽 | 板载 10k 上拉 |
| SD_CLK | 43 | 是 | TF 卡槽 |  |
| SD_CMD | 44 | 是 | TF 卡槽 | 板载 10k 上拉 |
| SD_DET | 45 | 是 | TF 卡槽 SWITCH | 板载 10k 上拉；插卡电平到货实测 |
| C5_RESET | 54 | 是 | 核心板内 → C5 CHIP_PU；亦到 J4-8 与下载切换开关 | 极性按 ESP-Hosted 配置核对 |
| I2S_DOUT | 9 | 保留 | P4 → ES8311 DSDIN |  |
| I2S_WS | 10 | 保留 | ES8311 LRCK |  |
| I2S_DIN | 11 | 保留 | ES8311 ASDOUT → P4 |  |
| I2S_BCLK | 12 | 保留 | ES8311 SCLK |  |
| I2S_MCLK | 13 | 保留 | ES8311 MCLK |  |
| CSI_RST | 26 | 保留 | 摄像头复位（经二极管，1.8 V 域） |  |
| PA_EN | 53 | 保留 | NS4150B 使能 | 板载 10k 下拉，默认关 |

传感器 I²C 备选：SDA GPIO22（J4-33）、SCL GPIO23（J4-34）。

## 6 I²C 器件

| 总线 | 端口 | SDA / SCL | 速率 | 器件 | 地址 | 供电 | 说明 |
|-|-|-|-|-|-|-|-|
| sensor | 1 | GPIO1 / GPIO2 | 100 kHz | SPS30 | 0x69 | VIN_5V | PM1.0/2.5/4.0/10；SEL 接 GND 进入 I²C |
| sensor | 1 | GPIO1 / GPIO2 | 100 kHz | SCD41 | 0x62 | +3V3 | CO₂；芯片可 5.5 V，但 VIH=0.7·VDD，3.3 V 总线下必须 3.3 V 供电；峰值 205 mA |
| sensor | 1 | GPIO1 / GPIO2 | 100 kHz | SHT40 | 0x44 | +3V3 | 温湿度；B 料号为 0x45，以扫描结果为准 |
| sensor | 1 | GPIO1 / GPIO2 | 100 kHz | SGP41 | 0x59 | +3V3 | VOC/NOx 原始信号；VIN 丝印不代表可接 5 V |
| board | 0 | GPIO7 / GPIO8 | 100 kHz | CHSC5432 | 0x2E | +3V3 | 电容触摸 |
| board | 0 | GPIO7 / GPIO8 | 100 kHz | ES8311 | 0x18 | +3V3 | 板载音频编解码器，首版不用，地址已占 |

- sensor 总线上拉：模块自带，上拉到 +3V3：SCD41 板 4.7 kΩ（v2.2）、SHT40 板 10 kΩ；分线板 R1/R2 预留不焊
- board 总线上拉：主板 R49/R52 10 kΩ + 转接板 R1/R2 10 kΩ → 并联约 5 kΩ，上拉到 +3V3

## 7 到货后核实

1. 主板：底板丝印版本为 V1.5；J4 的 1 脚（方形焊盘）与 5V / GND / 3V3 / IO1 / IO2 丝印和本表一致。
2. GPIO6：厂家核心板连接图显示 P4 GPIO6 ↔ C5 GPIO2，底板又把 GPIO6 用作 TP_RST。向厂家确认 C5 固件不在该脚输出（ESP-Hosted Host Wake-up）；若输出，触摸可能被复位或拉住。
3. F1 排线：同向还是反向、金手指朝向、1 脚对 1 脚。插反时 J3-1 的背光升压输出会落到转接板的 3.3 V 脚。
4. SCD41 / SHT40 红板：供电范围、上拉、针序取自 LaskaKit 开源原理图，默认所购板与其一致。用万用表确认 4 孔丝印为 SDA-SCL-GND-VCC，且板上无稳压器。
5. SGP41 紫板：确认无稳压/电平转换；量 SDA、SCL 对 VIN 的电阻判断有无上拉。
6. SPS30：成品线必须 5 根线全引出；按针位而不是线色确认 1-VDD … 5-GND。
7. 上电前断电量：5V 与 3V3 不通，二者对 GND 不短路；SDA、SCL 对 3V3 应为几 kΩ（各模块上拉并联），低于 1 kΩ 需去掉多余上拉。
8. 上电后量：SDA、SCL 空闲电平约 3.3 V，不得出现 5 V。
9. 3V3 纹波：SCD4x 数据手册要求峰峰值 ≤ 30 mV，主板 3.3 V 来自降压芯片，需实测。
10. microSD：核心板内 GPIO39–44 所在 IO 电源域的供电方式未见于公开资料，首次调卡时确认是否要启用片内 LDO。
11. 背光：板上丝印型号为 SY7200，PWM 频率按 SY7200A 资料取 25 kHz（EN 调光 20 kHz~1 MHz），到货后核对型号。
12. 横向安装方向：display.mount.rotate_ccw 默认 90（面板原生顶边朝右）。装进外壳后若画面上下颠倒，改为 270 重新生成；触摸坐标随之变换，无需另改。
