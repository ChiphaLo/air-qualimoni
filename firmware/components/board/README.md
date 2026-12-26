# board：板级驱动

| 文件 | 内容 |
|-|-|
| board_backlight.c | 背光 PWM（LEDC，25 kHz） |
| board_display.c | MIPI-DSI 屏（JD9365）、电容触摸（CHSC5432，独立任务 8 ms 轮询）；横屏 LVGL 经 PPA 旋转写入 2–3 块帧缓冲，PPA 合成层（整屏过渡），触摸坐标反变换；esp_lvgl_port 只提供任务、锁和时基 |
| board_sd.c | microSD（SDMMC 卡槽 0，4 线） |
| sensirion_hal_esp.c | 传感器 I²C 总线与 Sensirion 驱动的硬件抽象层；总线异常时快速失败，避免忙等 |

所有引脚和屏幕时序都取自 ../../../hardware/generated/board_pins.h，本组件里不写数字。

## 来源

- jd9365_init_cmds.h：原样复制自 osptek/display-tft-5inch-720x1280（提交 b801bbf）
  examples/esp32p4-idf5-jd9365-mipi-lvgl-port-lvgl9/main/，CC BY 4.0，© OSPTEK 鱼鹰光电。
- ../esp_lcd_touch_chsc5432/：复制自同一例程的 components/，Apache-2.0；改动一处：只读配置的触点数（单点读 7 字节）。
