/* 板级驱动：把 hardware/generated/board_pins.h 里的引脚接到 ESP-IDF 外设上。 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_pins.h"
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 背光。底板上 EN 脚有上拉，上电即亮，所以这个函数要在 app_main 一开始就调用（调用后背光为灭）。 */
esp_err_t board_backlight_init(void);
void board_backlight_set(uint8_t percent); /* 0 = 灭，100 = 最亮 */

/* 传感器 I2C 总线。成功后 Sensirion 驱动（sensirion_i2c_hal.h）即可使用。 */
esp_err_t board_sensor_bus_init(void);
/* 拆掉并重建传感器总线，途中用手动时钟让卡在传输半途的从机放开 SDA。
 * 返回 SDA、SCL 是否都已回到高电平。只能在采集任务里调用。 */
bool board_sensor_bus_recover(void);

/* MIPI-DSI 屏 + 电容触摸 + LVGL 任务。触摸初始化失败只记日志，不算失败。
 * 之后访问 LVGL 必须先 board_lvgl_lock()。 */
esp_err_t board_display_init(lv_display_t **disp);
bool board_lvgl_lock(uint32_t timeout_ms);
void board_lvgl_unlock(void);

/* 合成层（规则见 components/fbswap/include/fbswap.h）：整屏过渡时由 PPA 把纹理直接拷进帧缓冲。
 * 只能在 LVGL 任务里调用。CONFIG_AM_UI_COMPOSITOR 关闭时 board_comp_tex_new 返回 NULL。 */
typedef struct board_tex board_tex_t;
typedef struct {
    board_tex_t *tex;
    int32_t x, y;
} board_comp_layer_t;
board_tex_t *board_comp_tex_new(int32_t w, int32_t h);
void board_comp_tex_free(board_tex_t *t);
bool board_comp_tex_grab(board_tex_t *t, int32_t x, int32_t y);
bool board_comp_tex_load(board_tex_t *t, const void *px, uint32_t stride_bytes, int32_t w, int32_t h);
void board_comp_set(const lv_area_t *win, const board_comp_layer_t *layers, int n, lv_color_t fill);
void board_copy_bench(void); /* CONFIG_AM_UI_BENCH：拷贝吞吐自测，结果写日志 */

/* 挂载 TF 卡（FAT）。没插卡时返回错误，系统照常运行。 */
esp_err_t board_sd_mount(const char *mount_point);

#ifdef __cplusplus
}
#endif
