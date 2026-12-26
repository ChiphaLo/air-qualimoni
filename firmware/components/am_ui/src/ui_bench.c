/* 动画性能自测：按固定脚本触发各类过渡，结束后逐段输出帧数、每帧耗时、起步时间和每帧拷贝/旋转的像素数。
 * 固件里在 menuconfig 打开 AM_UI_BENCH 后开机自动跑一遍（串口日志）；模拟器用 --bench。
 * 手指拖动翻页用一个"脚本手指"（额外的指针输入设备）来做，走的是和真手指完全相同的路径。 */
#include "ui_internal.h"

typedef enum { B_GOTO, B_SWIPE, B_WIFI_OPEN, B_WIFI_CLOSE, B_THEME_FLIP, B_THEME_RESTORE, B_THEME_TAP } bench_op_t;

/* B_THEME_TAP 的参数：在设置页的主题分段按钮上点哪一格；TAP_OTHER = 点与当前配色相反的那格，TAP_SAVED = 点开始时的设置 */
#define TAP_OTHER (-1)
#define TAP_SAVED (-2)

static const struct {
    bench_op_t op;
    int arg;
    uint32_t wait_ms;
} s_steps[] = {
    {B_GOTO, AM_UI_PAGE_TREND, 900},  {B_GOTO, AM_UI_PAGE_DEVICE, 900}, {B_GOTO, AM_UI_PAGE_SETTINGS, 900},
    {B_GOTO, AM_UI_PAGE_HOME, 900},   {B_SWIPE, -1, 1200},              {B_SWIPE, -1, 1200},
    {B_SWIPE, +1, 1200},              {B_SWIPE, +1, 1200},              {B_WIFI_OPEN, 0, 1500},
    {B_WIFI_CLOSE, 0, 900},           {B_THEME_FLIP, 0, 1300},          {B_THEME_RESTORE, 0, 1300},
    /* 在设置页里用手指来回点 深色 / 浅色（和真人操作同一条路径，会写闪存）：先等卷帘做完再点，再在卷帘途中连点 */
    {B_GOTO, AM_UI_PAGE_SETTINGS, 1200}, {B_THEME_TAP, TAP_OTHER, 1500}, {B_THEME_TAP, TAP_OTHER, 1500},
    {B_THEME_TAP, TAP_OTHER, 1500},      {B_THEME_TAP, TAP_OTHER, 1500}, {B_THEME_TAP, TAP_OTHER, 300},
    {B_THEME_TAP, TAP_OTHER, 300},       {B_THEME_TAP, TAP_OTHER, 200},  {B_THEME_TAP, TAP_OTHER, 200},
    {B_THEME_TAP, TAP_OTHER, 120},       {B_THEME_TAP, TAP_OTHER, 120},  {B_THEME_TAP, TAP_OTHER, 1500},
    {B_THEME_TAP, TAP_SAVED, 1500},      {B_GOTO, AM_UI_PAGE_HOME, 900},
};
#define N_STEPS (sizeof(s_steps) / sizeof(s_steps[0]))

static struct {
    lv_timer_t *timer;
    unsigned step;
    uint8_t theme, saved_theme;
    void (*done)(void);
} b;

/* ── 脚本手指：滑动 = 按住 60 ms，280 ms 内竖向移动 dy，再停 40 ms 松开；点按 = 在 (x, y) 按 80 ms ── */
#define SW_X 700
#define SW_HOLD 60
#define SW_MOVE 280
#define SW_DY 380
#define TAP_MS 80

static struct {
    lv_indev_t *indev;
    uint32_t t0;
    int dir; /* -1 往上推（下一页），+1 往下拉；0 = 没在滑 */
    bool tap;
    lv_point_t at;
} sw;

static void swipe_read_cb(lv_indev_t *indev, lv_indev_data_t *d)
{
    (void)indev;
    if (sw.tap) {
        d->point = sw.at;
        d->state = LV_INDEV_STATE_PRESSED;
        if (lv_tick_elaps(sw.t0) >= TAP_MS) {
            d->state = LV_INDEV_STATE_RELEASED;
            sw.tap = false;
        }
        return;
    }
    const int32_t y0 = UI_H / 2 - sw.dir * SW_DY / 2;
    d->point.x = SW_X;
    if (sw.dir == 0) {
        d->point.y = UI_H / 2;
        d->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    uint32_t t = lv_tick_elaps(sw.t0);
    int32_t y = y0;
    if (t >= SW_HOLD + SW_MOVE) {
        y = y0 + sw.dir * SW_DY;
    } else if (t > SW_HOLD) {
        y = y0 + sw.dir * SW_DY * (int32_t)(t - SW_HOLD) / SW_MOVE;
    }
    d->point.y = y;
    d->state = LV_INDEV_STATE_PRESSED;
    if (t >= SW_HOLD + SW_MOVE + 40) {
        d->state = LV_INDEV_STATE_RELEASED;
        sw.dir = 0;
    }
}

static void finger_init(void)
{
    if (!sw.indev) {
        sw.indev = lv_indev_create();
        lv_indev_set_type(sw.indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(sw.indev, swipe_read_cb);
    }
}

static void swipe_start(int dir)
{
    finger_init();
    sw.t0 = lv_tick_get();
    sw.dir = dir;
}

/* 点设置页主题分段按钮的第 idx 格（三格等宽） */
static void theme_tap(int idx)
{
    lv_obj_t *seg = ui_settings_theme_seg();
    if (!seg) {
        ui_backend_log("[bench] 找不到主题按钮");
        return;
    }
    if (idx == TAP_OTHER) {
        idx = g_ui_pal.dark ? 1 : 0;
    } else if (idx == TAP_SAVED) {
        idx = b.saved_theme;
    }
    lv_area_t a;
    lv_obj_get_coords(seg, &a);
    finger_init();
    sw.at.x = a.x1 + lv_area_get_width(&a) * (2 * idx + 1) / 6;
    sw.at.y = (a.y1 + a.y2) / 2;
    sw.t0 = lv_tick_get();
    sw.dir = 0;
    sw.tap = true;
    char line[64];
    snprintf(line, sizeof(line), "[bench] 点主题第 %d 格 (%d, %d)", idx, (int)sw.at.x, (int)sw.at.y);
    ui_backend_log(line);
}

static void report(void)
{
    const ui_perf_session_t *s;
    int n = ui_perf_sessions(&s);
    char line[200];
    ui_perf_format(NULL, line, sizeof(line), true);
    ui_backend_log(line);
    for (int i = 0; i < n; i++) {
        if (s[i].frames == 0) {
            continue;
        }
        ui_perf_format(&s[i], line, sizeof(line), false);
        ui_backend_log(line);
    }
}

static void step_cb(lv_timer_t *t)
{
    if (b.step >= N_STEPS) {
        lv_timer_delete(t);
        b.timer = NULL;
        report();
        if (b.done) {
            b.done();
        }
        return;
    }
    const unsigned i = b.step++;
    switch (s_steps[i].op) {
    case B_GOTO:
        am_ui_goto((am_ui_page_t)s_steps[i].arg, true);
        break;
    case B_SWIPE:
        swipe_start(s_steps[i].arg);
        break;
    case B_WIFI_OPEN:
        ui_wifi_open();
        break;
    case B_WIFI_CLOSE:
        ui_wifi_close();
        break;
    case B_THEME_FLIP:
        b.theme = ui_cfg()->theme;
        ui_cfg()->theme = g_ui_pal.dark ? 1 : 0; /* 只改内存里的设置，不写闪存 */
        ui_theme_changed();
        break;
    case B_THEME_RESTORE:
        ui_cfg()->theme = b.theme;
        ui_theme_changed();
        break;
    case B_THEME_TAP:
        theme_tap(s_steps[i].arg);
        break;
    }
    lv_timer_set_period(t, s_steps[i].wait_ms);
}

void am_ui_bench_start(void (*done)(void))
{
    if (b.timer) {
        return;
    }
    b.step = 0;
    b.done = done;
    b.saved_theme = ui_cfg()->theme;
    ui_perf_clear();
    am_ui_goto(AM_UI_PAGE_HOME, false);
    b.timer = lv_timer_create(step_cb, 1500, NULL);
}

