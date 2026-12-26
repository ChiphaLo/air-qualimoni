/* 自动生成，请勿手改。
 * 来源: hardware/pinmap.yaml  hw_rev=proto-1  updated=2026-11-16
 * 重新生成: python hardware/tools/gen_pinmap.py
 * 本文件不依赖 ESP-IDF 头文件，固件与 PC 端模拟界面共用。 */
#pragma once

#define BOARD_HW_REV "proto-1"

/* ---- GPIO（-1 = 固件不配置；BOARD_NET_* 记录该信号实际所在的 GPIO）---- */
#define BOARD_PIN_SENSOR_I2C_SDA   (1)   /* J4-18 → 分线板 P1-5；开漏；LP_GPIO1/XTAL_32K_P，不启用外部 32k 晶振 */
#define BOARD_PIN_SENSOR_I2C_SCL   (2)   /* J4-19 → 分线板 P1-6；开漏；MTCK，不使用引脚 JTAG */
#define BOARD_PIN_LCD_RST          (5)   /* J3-6 → LCD-13；低有效；主板 R53/C14 + 转接板 R5/C5 上拉 RC。厂家例程未驱动（-1） */
#define BOARD_PIN_LCD_TE           (-1)   /* J3-7 → LCD-12；撕裂同步输入；DSI 视频模式不需要 */
#define BOARD_NET_LCD_TE           (4)
#define BOARD_PIN_LCD_BL_PWM       (20)   /* SY7200 EN（板内）；高有效；R1 10k 上拉，上电即亮，固件需尽早拉低 */
#define BOARD_PIN_TOUCH_I2C_SDA    (7)   /* J3-26 → LCD-3；与板载 ES8311、CSI 电平转换共用 */
#define BOARD_PIN_TOUCH_I2C_SCL    (8)   /* J3-27 → LCD-2；同上 */
#define BOARD_PIN_TOUCH_INT        (21)   /* J3-25 → LCD-4；低有效；转接板 R3 10k 上拉 */
#define BOARD_PIN_TOUCH_RST        (-1)   /* J3-28 → LCD-5；核心板内同时连 C5 GPIO2（ESP-Hosted 主机唤醒线）；靠转接板 R4/C1 上电复位，固件不驱动 */
#define BOARD_NET_TOUCH_RST        (6)
#define BOARD_PIN_C5_SDIO_CLK      (18)   /* 核心板内 → C5 GPIO9 */
#define BOARD_PIN_C5_SDIO_CMD      (19)   /* 核心板内 → C5 GPIO10 */
#define BOARD_PIN_C5_SDIO_D0       (14)   /* 核心板内 → C5 GPIO8 */
#define BOARD_PIN_C5_SDIO_D1       (15)   /* 核心板内 → C5 GPIO7 */
#define BOARD_PIN_C5_SDIO_D2       (16)   /* 核心板内 → C5 GPIO14 */
#define BOARD_PIN_C5_SDIO_D3       (17)   /* 核心板内 → C5 GPIO13 */
#define BOARD_PIN_C5_RESET         (54)   /* 核心板内 → C5 CHIP_PU；亦到 J4-8 与下载切换开关；极性按 ESP-Hosted 配置核对 */
#define BOARD_PIN_SD_CLK           (43)   /* TF 卡槽 */
#define BOARD_PIN_SD_CMD           (44)   /* TF 卡槽；板载 10k 上拉 */
#define BOARD_PIN_SD_D0            (39)   /* TF 卡槽；板载 10k 上拉 */
#define BOARD_PIN_SD_D1            (40)   /* TF 卡槽；板载 10k 上拉 */
#define BOARD_PIN_SD_D2            (41)   /* TF 卡槽；板载 10k 上拉 */
#define BOARD_PIN_SD_D3            (42)   /* TF 卡槽；板载 10k 上拉 */
#define BOARD_PIN_SD_DET           (45)   /* TF 卡槽 SWITCH；板载 10k 上拉；插卡电平到货实测 */
#define BOARD_PIN_UART0_TX         (37)   /* CH343P（开关拨 P4） */
#define BOARD_PIN_UART0_RX         (38)   /* CH343P（开关拨 P4） */
#define BOARD_PIN_BOOT_KEY         (-1)   /* BOOT 按键；启动 strapping，运行期可读作按键 */
#define BOARD_NET_BOOT_KEY         (35)
#define BOARD_PIN_I2S_MCLK         (-1)   /* ES8311 MCLK */
#define BOARD_NET_I2S_MCLK         (13)
#define BOARD_PIN_I2S_BCLK         (-1)   /* ES8311 SCLK */
#define BOARD_NET_I2S_BCLK         (12)
#define BOARD_PIN_I2S_WS           (-1)   /* ES8311 LRCK */
#define BOARD_NET_I2S_WS           (10)
#define BOARD_PIN_I2S_DIN          (-1)   /* ES8311 ASDOUT → P4 */
#define BOARD_NET_I2S_DIN          (11)
#define BOARD_PIN_I2S_DOUT         (-1)   /* P4 → ES8311 DSDIN */
#define BOARD_NET_I2S_DOUT         (9)
#define BOARD_PIN_PA_EN            (-1)   /* NS4150B 使能；板载 10k 下拉，默认关 */
#define BOARD_NET_PA_EN            (53)
#define BOARD_PIN_CSI_RST          (-1)   /* 摄像头复位（经二极管，1.8 V 域） */
#define BOARD_NET_CSI_RST          (26)

/* ---- I2C: sensor ---- */
#define BOARD_I2C_SENSOR_PORT            (1)
#define BOARD_I2C_SENSOR_SDA             BOARD_PIN_SENSOR_I2C_SDA
#define BOARD_I2C_SENSOR_SCL             BOARD_PIN_SENSOR_I2C_SCL
#define BOARD_I2C_SENSOR_FREQ_HZ         (100000)
#define BOARD_I2C_SENSOR_INTERNAL_PULLUP (0)
#define BOARD_I2C_ADDR_SPS30        (0x69)
#define BOARD_I2C_ADDR_SCD41        (0x62)
#define BOARD_I2C_ADDR_SHT40        (0x44)
#define BOARD_I2C_ADDR_SGP41        (0x59)

/* ---- I2C: board ---- */
#define BOARD_I2C_BOARD_PORT            (0)
#define BOARD_I2C_BOARD_SDA             BOARD_PIN_TOUCH_I2C_SDA
#define BOARD_I2C_BOARD_SCL             BOARD_PIN_TOUCH_I2C_SCL
#define BOARD_I2C_BOARD_FREQ_HZ         (100000)
#define BOARD_I2C_BOARD_INTERNAL_PULLUP (0)
#define BOARD_I2C_ADDR_CHSC5432     (0x2E)
#define BOARD_I2C_ADDR_ES8311       (0x18)

/* ---- 屏幕 ---- */
#define BOARD_LCD_H_RES             (720)
#define BOARD_LCD_V_RES             (1280)
#define BOARD_LCD_BITS_PER_PIXEL    (16)
#define BOARD_DSI_LANES             (2)
#define BOARD_DSI_LANE_MBPS         (870)
#define BOARD_DSI_DPI_CLK_MHZ       (60)
#define BOARD_DSI_PHY_LDO_CHAN      (3)
#define BOARD_DSI_PHY_LDO_MV        (2500)
#define BOARD_LCD_HBP                (42)
#define BOARD_LCD_HSYNC              (8)
#define BOARD_LCD_HFP                (42)
#define BOARD_LCD_VBP                (12)
#define BOARD_LCD_VSYNC              (4)
#define BOARD_LCD_VFP                (24)
#define BOARD_LCD_BL_PWM_HZ         (25000)
#define BOARD_LCD_BL_ACTIVE_HIGH    (1)
/* 界面方向：逻辑分辨率与相对面板的逆时针转角（PPA 旋转后写入面板帧缓冲） */
#define BOARD_LCD_ROTATE_CCW        (90)
#define BOARD_UI_H_RES              (1280)
#define BOARD_UI_V_RES              (720)

/* ---- 触摸 ---- */
#define BOARD_TOUCH_X_MAX            (720)
#define BOARD_TOUCH_Y_MAX            (1280)
#define BOARD_TOUCH_SWAP_XY          (0)
#define BOARD_TOUCH_MIRROR_X         (0)
#define BOARD_TOUCH_MIRROR_Y         (0)

/* ---- microSD ---- */
#define BOARD_SDMMC_SLOT            (0)
#define BOARD_SDMMC_WIDTH           (4)
