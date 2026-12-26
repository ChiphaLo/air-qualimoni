#pragma once

#include <stdio.h>
#include <string.h>

#include "am_ui.h"
#include "ui_backend.h"

LV_FONT_DECLARE(am_font_22)
LV_FONT_DECLARE(am_font_28)
LV_FONT_DECLARE(am_font_36)
LV_FONT_DECLARE(am_font_num_56)
LV_FONT_DECLARE(am_font_lvl_96)

/* 版面（1280×720 横屏）：左侧导航栏 + 右侧内容区；内容区里四页竖向排列，任何一页都不需要滚动 */
#define UI_W 1280
#define UI_H 720
#define UI_RAIL_W 112
#define UI_PAGE_W (UI_W - UI_RAIL_W)
#define UI_PAGE_H UI_H
#define UI_PAD 24
#define UI_GAP 20
#define UI_RADIUS 28
#define UI_COL_W ((UI_PAGE_W - 2 * UI_PAD - UI_GAP) / 2) /* 两栏页面的栏宽 */

/* 配色：深色、浅色两套，切换主题时整套界面按新配色重建 */
typedef struct {
    lv_color_t bg, card, card_pr, line, text, muted, dim, accent, on_fill, good, fair, poor, bad;
    bool dark;
} ui_palette_t;
extern ui_palette_t g_ui_pal;
void ui_palette_set(bool dark);

#define UI_C_BG (g_ui_pal.bg)
#define UI_C_CARD (g_ui_pal.card)
#define UI_C_CARD_PR (g_ui_pal.card_pr)
#define UI_C_LINE (g_ui_pal.line)
#define UI_C_TEXT (g_ui_pal.text)
#define UI_C_MUTED (g_ui_pal.muted)
#define UI_C_DIM (g_ui_pal.dim)
#define UI_C_ACCENT (g_ui_pal.accent)
#define UI_C_ON_FILL (g_ui_pal.on_fill) /* 彩色底（强调色、等级色）上的文字 */
#define UI_C_GOOD (g_ui_pal.good)
#define UI_C_FAIR (g_ui_pal.fair)
#define UI_C_POOR (g_ui_pal.poor)
#define UI_C_BAD (g_ui_pal.bad)

/* 字体里额外带的 FontAwesome 图标 */
#define UI_SYM_CHART "\xEF\x88\x81"  /* U+F201 chart-line */
#define UI_SYM_CHIP "\xEF\x8B\x9B"   /* U+F2DB microchip */
#define UI_SYM_LOCK "\xEF\x80\xA3"   /* U+F023 lock */

#define UI_ANIM_FAST 180
#define UI_ANIM_MED 320
#define UI_ANIM_SLOW 600
#define UI_ANIM_PAGE 300 /* 换页 */
#define UI_ANIM_FADE 400 /* 主题卷帘 */

/* 面板对象带这个标志，便于找出最上层的面板 */
#define UI_FLAG_SHEET LV_OBJ_FLAG_USER_1

/* ── 公共小工具（ui_common.c） ── */
lv_color_t ui_level_color(am_level_t lvl);
const char *ui_level_text(am_level_t lvl);
const char *ui_metric_name(am_metric_t m);
/* 定点格式化，不依赖 printf 的浮点支持 */
void ui_fmt_value(char *buf, size_t cap, float v, int decimals);
void ui_fmt_clock(char *buf, size_t cap, uint32_t epoch, int tz_min);

lv_obj_t *ui_box(lv_obj_t *parent); /* 无样式、不接收触摸的容器 */
lv_obj_t *ui_card(lv_obj_t *parent);
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text);
void ui_set_text(lv_obj_t *label, const char *text); /* 文本没变就不重绘 */
void ui_make_pressable(lv_obj_t *obj);               /* 按下时收缩并变亮 */
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user_data);
/* 分段单选；map 以 "" 结尾。选中项用 lv_buttonmatrix_get_selected_button() 读取 */
lv_obj_t *ui_segmented(lv_obj_t *parent, const char *const map[], uint32_t checked);
/* 卡片里的一行：左边名称，返回右边的值标签 */
lv_obj_t *ui_row(lv_obj_t *card, const char *name, lv_obj_t **row_out);
/* 点了会打开面板的一行，右端带箭头 */
lv_obj_t *ui_nav_row(lv_obj_t *card, const char *name, lv_event_cb_t cb);
/* 两栏页面：返回左右两栏（竖向排列卡片） */
void ui_page_columns(lv_obj_t *page, lv_obj_t **left, lv_obj_t **right);
lv_obj_t *ui_list_card(lv_obj_t *col);

/* 数值滚动动画 */
typedef struct {
    lv_obj_t *label;
    float from, to, shown;
    uint8_t decimals;
    bool valid, inited;
} ui_num_t;
void ui_num_init(ui_num_t *n, lv_obj_t *label, uint8_t decimals);
void ui_num_set(ui_num_t *n, float v, bool valid);

/* 颜色渐变动画 */
typedef void (*ui_color_apply_t)(lv_obj_t *obj, lv_color_t c);
typedef struct {
    lv_obj_t *obj;
    ui_color_apply_t apply;
    lv_color_t from, to;
    bool inited;
} ui_color_t;
void ui_color_init(ui_color_t *c, lv_obj_t *obj, ui_color_apply_t apply);
void ui_color_set(ui_color_t *c, lv_color_t target);
void ui_apply_bg(lv_obj_t *obj, lv_color_t c);
void ui_apply_text(lv_obj_t *obj, lv_color_t c);
void ui_apply_arc(lv_obj_t *obj, lv_color_t c);

void ui_toast(const char *text);
bool ui_toast_shown(void);
/* 从底部滑入的全屏面板；返回内容区。关闭用 ui_sheet_close(内容区)。
 * 面板建在当前屏幕上（不放顶层），这样它盖住的页面在重绘时会被整块跳过。
 * 标题栏右侧可放操作按钮：ui_sheet_header(内容区) 返回标题栏里关闭按钮左边的一个横向容器 */
lv_obj_t *ui_sheet_open(const char *title);
lv_obj_t *ui_sheet_header(lv_obj_t *content);
void ui_sheet_close(lv_obj_t *content);
/* 文本输入面板；确认时回调。hint 非空时显示在输入框下方（用带后备字库的 28 px 字体，可显示任意网络名） */
typedef void (*ui_text_done_t)(const char *text, void *user_data);
void ui_text_input(const char *title, const char *hint, const char *initial, int max_len, ui_text_done_t done,
                   void *user_data);

/* ── 各页面 ── */
void ui_home_create(lv_obj_t *page);
void ui_home_update(const ui_status_t *st);
void ui_trend_create(lv_obj_t *page);
void ui_trend_update(const ui_status_t *st, bool force);
/* fade = 折线淡入（在趋势页里切换指标时用；从别的页跳过来时由换页动画负责过渡） */
void ui_trend_select(am_metric_t m, int range_idx, bool fade);
void ui_trend_current(am_metric_t *m, int *range_idx);
void ui_device_create(lv_obj_t *page);
void ui_device_update(const ui_status_t *st);
/* 一颗传感器的状态文字与颜色（c 可为 NULL），返回是否有故障 */
bool ui_sensor_state(const ui_status_t *st, am_sensor_id_t id, const char **text, lv_color_t *c);
const char *ui_sensor_model(am_sensor_id_t id);
void ui_settings_create(lv_obj_t *page);
lv_obj_t *ui_settings_theme_seg(void); /* 主题的分段按钮（自测脚本用来"点"它） */
void ui_settings_update(const ui_status_t *st);
void ui_wifi_open(void);
void ui_wifi_close(void);
/* 固件升级面板（ui_ota.c） */
void ui_ota_open(void);
void ui_ota_update(const ui_status_t *st);

/* ── 过渡动画（ui_fx.c） ──
 * 整页移动时如果让 LVGL 每帧重画所有控件再旋转整屏，P4 上一帧要几十毫秒。过渡期间用一层遮罩盖住真实控件，
 * 画面由显示驱动的合成层用预先准备好的纹理直接拼出来（见 ui_fx.c 开头）；不支持合成层时退回移动截图。 */
typedef void (*ui_fx_progress_t)(int32_t permille);
typedef void (*ui_fx_prepare_t)(int page);
/* 每次建好页面后调用：pager 的第 i 个子对象是第 i 页；prepare 在给某页截图前调用。页面缓存随之作废 */
void ui_fx_init(lv_obj_t *pager, ui_fx_prepare_t prepare);
void ui_fx_page_changed(int page); /* 某页内容变了（不在屏幕上时）：缓存的图作废 */
int32_t ui_fx_comp_px(void);       /* 当前每帧由合成层拷贝的像素数，0 = 没在合成 */
bool ui_fx_comp_win(lv_area_t *out); /* 正在合成时给出合成窗口 */
bool ui_fx_busy(void);
void ui_fx_finish(void); /* 立即结束正在进行的过渡 */
/* 内容区竖向换页：往后翻新页从下方进入，往前翻从上方进入。准备失败返回 false（调用方直接跳页） */
bool ui_fx_slide(int from, int to, ui_fx_progress_t progress);
/* 手指拖动翻页：pager 开始滚动时 begin，每次滚动 update，滚动彻底停下后 end。prepare 在给某页截图前调用 */
void ui_fx_drag_begin(lv_obj_t *pager, ui_fx_prepare_t prepare);
void ui_fx_drag_update(void);
bool ui_fx_drag_active(void);
void ui_fx_drag_end(void);
void ui_fx_sheet_in(lv_obj_t *sheet);  /* sheet 刚建好：先隐藏，等调用方填完内容后截图滑入 */
void ui_fx_sheet_out(lv_obj_t *sheet); /* 截图后（异步）删除 sheet 并滑出 */
void ui_fx_theme_prepare(void);        /* 换主题前：给旧界面截图 */
void ui_fx_theme_run(void);            /* 换主题后：新界面从上往下卷帘盖过旧界面 */

/* ── 渲染性能记录（ui_perf.c）：每帧的渲染耗时与重画面积，按过渡分段统计 ── */
typedef struct {
    const char *name;
    uint32_t frames;
    int64_t px_sum, px_max;         /* 每帧重画的像素数 */
    int64_t render_sum, render_max; /* 每帧耗时（µs）：固件里含 PPA 旋转与换页等待 */
    int64_t prep_us;                /* 过渡开始前的截图耗时（µs） */
    int64_t ppa_px;                 /* 过渡开始前由 PPA 拷贝/旋转的像素数（拷屏幕、写纹理） */
    int64_t comp_sum;               /* 合成层拷贝的像素数（各帧之和） */
    int64_t first_us;               /* 从开始到第一帧画完（µs）：点下去多久画面开始动 */
    int64_t first_dt;               /* 第一帧本身的耗时（µs） */
    int64_t span_us;                /* 从开始到结束的墙钟时间（µs） */
    int64_t tail_us;                /* 结束后撤掉遮罩、重画真实界面的那一帧（µs）：画面不变，只占一帧时间 */
} ui_perf_session_t;
void ui_perf_init(lv_display_t *disp);
void ui_perf_begin(const char *name);
void ui_perf_end(void);
void ui_perf_add_prep(int64_t us);
void ui_perf_add_ppa(int64_t px);
void ui_perf_add_overhead(int64_t us); /* 模拟器：本帧里属于"模拟面板"的耗时，不计入渲染 */
int ui_perf_sessions(const ui_perf_session_t **out); /* 最近的若干段，按时间先后 */
void ui_perf_clear(void);
/* 一段的统计写成一行；header 为 true 时写表头 */
void ui_perf_format(const ui_perf_session_t *s, char *out, size_t n, bool header);
void ui_perf_live_log(bool on); /* 每段过渡结束后自动写一行日志 */

/* ── 主框架（ui_main.c） ── */
am_settings_t *ui_cfg(void);       /* 当前设置的内存副本 */
void ui_theme_changed(void);       /* 设置里改了主题之后调用 */
void ui_cfg_commit(void);          /* 保存并生效 */
const ui_status_t *ui_status(void);
