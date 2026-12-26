/* 触摸界面（LVGL 9）。只依赖 lvgl、am_core 和 ui_backend.h，固件与 PC 模拟器共用。 */
#pragma once

#include "am_types.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { AM_UI_PAGE_HOME = 0, AM_UI_PAGE_TREND, AM_UI_PAGE_DEVICE, AM_UI_PAGE_SETTINGS, AM_UI_PAGE_COUNT } am_ui_page_t;

/* 在 LVGL 线程里调用一次。屏幕须为 1280×720（横屏）。 */
void am_ui_init(lv_display_t *disp);

void am_ui_goto(am_ui_page_t page, bool anim);
am_ui_page_t am_ui_current_page(void);
bool am_ui_asleep(void);
void am_ui_show_trend(am_metric_t m, int range_idx, bool anim);
void am_ui_open_wifi(void);

/* 动画性能自测：依次做一遍换页、手指拖动翻页、面板、主题切换，结束后把每段的帧数、帧率、每帧耗时、
 * 起步时间与每帧拷贝/旋转的像素数写进日志。
 * done 非空时在结束后调用（模拟器用）。 */
void am_ui_bench_start(void (*done)(void));
/* 每段过渡结束后自动写一行同样格式的日志 */
void am_ui_perf_log(bool on);

#ifdef __cplusplus
}
#endif
