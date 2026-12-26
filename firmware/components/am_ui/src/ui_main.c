/* 主框架：左侧导航栏（时钟、四个页面、状态图标）、右侧竖向排列的四个页面、息屏与唤醒、主题切换。
 * 换页、拖动翻页、面板、主题切换的动画都交给 ui_fx.c，见那里的说明。 */
#include "ui_internal.h"

#define NAV_Y0 118     /* 第一个导航项的顶边：四项在时钟与状态图标之间居中 */
#define NAV_PITCH 100  /* 导航项间距 */
#define NAV_H 96
#define PILL_W 76
#define PILL_H 44
#define PILL_DY 11     /* 指示块相对导航项顶边 */
#define LIGHT_FROM_H 7 /* 自动主题：本地时间 7:00–19:00 用浅色 */
#define LIGHT_TO_H 19
#define AUTO_IDLE_MS 10000 /* 自动切换只在无人操作这么久之后进行，不打断正在用的人 */

static struct {
    lv_obj_t *clock, *ic_wifi, *ic_up, *ic_sd;
    lv_obj_t *pager;
    lv_obj_t *nav_icon[AM_UI_PAGE_COUNT], *nav_text[AM_UI_PAGE_COUNT];
    lv_obj_t *pill;
    int cur;
    bool asleep;
    lv_obj_t *sleep_cover;
    int bl_shown;
    ui_status_t st;
    am_settings_t cfg;
    lv_display_t *disp;
    bool prog_scroll;          /* 程序在跳页（不是手指在拖） */
    bool sliding;              /* 点导航的换页动画进行中：指示块由动画驱动 */
    int slide_from, slide_to;
    lv_timer_t *drag_end_timer;
} g;

am_settings_t *ui_cfg(void)
{
    return &g.cfg;
}

void ui_cfg_commit(void)
{
    am_settings_sanitize(&g.cfg);
    ui_backend_apply_settings(&g.cfg);
}

const ui_status_t *ui_status(void)
{
    return &g.st;
}

/* ── 背光 ── */
static void bl_exec(void *var, int32_t v)
{
    (void)var;
    g.bl_shown = v;
    ui_backend_set_backlight((uint8_t)v);
}

static void backlight_fade(int to, uint32_t ms)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &g.bl_shown);
    lv_anim_set_exec_cb(&a, bl_exec);
    lv_anim_set_values(&a, g.bl_shown, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_start(&a);
}

static void refresh_now(void);

static void wake_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED && g.asleep) {
        g.asleep = false;
        backlight_fade(g.cfg.brightness, UI_ANIM_MED);
        refresh_now();
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        /* 这一下触摸只用来唤醒：松手后才撤掉遮罩，不会点到下面的控件 */
        lv_obj_delete_async(g.sleep_cover);
        g.sleep_cover = NULL;
    }
}

static void sleep_cover_create(void)
{
    if (!g.sleep_cover) {
        g.sleep_cover = ui_box(lv_layer_top());
        lv_obj_set_size(g.sleep_cover, UI_W, UI_H);
        lv_obj_add_flag(g.sleep_cover, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(g.sleep_cover, wake_cb, LV_EVENT_ALL, NULL);
    }
}

static void sleep_check(void)
{
    if (g.asleep || g.cfg.screen_off_s == 0) {
        return;
    }
    if (lv_display_get_inactive_time(NULL) < (uint32_t)g.cfg.screen_off_s * 1000u) {
        return;
    }
    g.asleep = true;
    backlight_fade(0, UI_ANIM_SLOW);
    sleep_cover_create();
}

static bool sheet_open(void)
{
    lv_obj_t *scr = lv_display_get_screen_active(g.disp);
    uint32_t n = lv_obj_get_child_count(scr);
    for (uint32_t i = 0; i < n; i++) {
        if (lv_obj_has_flag(lv_obj_get_child(scr, (int32_t)i), UI_FLAG_SHEET)) {
            return true;
        }
    }
    return false;
}

/* ── 导航栏 ── */
static void nav_highlight(int idx)
{
    for (int i = 0; i < AM_UI_PAGE_COUNT; i++) {
        lv_color_t c = (i == idx) ? UI_C_ACCENT : UI_C_MUTED;
        lv_obj_set_style_text_color(g.nav_icon[i], c, 0);
        lv_obj_set_style_text_color(g.nav_text[i], c, 0);
    }
}

/* pos：以页为单位、乘 1000 的位置（1500 = 第 1 页和第 2 页正中间） */
static void pill_at(int32_t pos)
{
    lv_obj_set_y(g.pill, NAV_Y0 + PILL_DY + pos * NAV_PITCH / 1000);
}

static void nav_click_cb(lv_event_t *e)
{
    am_ui_goto((am_ui_page_t)(intptr_t)lv_event_get_user_data(e), true);
}

static void rail_create(lv_obj_t *scr)
{
    static const char *const icons[AM_UI_PAGE_COUNT] = {LV_SYMBOL_HOME, UI_SYM_CHART, UI_SYM_CHIP, LV_SYMBOL_SETTINGS};
    static const char *const names[AM_UI_PAGE_COUNT] = {"首页", "趋势", "设备", "设置"};

    lv_obj_t *rail = ui_box(scr);
    lv_obj_set_size(rail, UI_RAIL_W, UI_H);
    lv_obj_set_pos(rail, 0, 0);
    lv_obj_set_style_bg_color(rail, UI_C_CARD, 0);
    lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);

    g.clock = ui_label(rail, &am_font_28, UI_C_TEXT, "--:--");
    lv_obj_align(g.clock, LV_ALIGN_TOP_MID, 0, 34);

    g.pill = ui_box(rail);
    lv_obj_set_size(g.pill, PILL_W, PILL_H);
    lv_obj_set_x(g.pill, (UI_RAIL_W - PILL_W) / 2);
    lv_obj_set_style_radius(g.pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(g.pill, UI_C_ACCENT, 0);
    lv_obj_set_style_bg_opa(g.pill, g_ui_pal.dark ? 52 : 32, 0);
    pill_at(0);

    for (int i = 0; i < AM_UI_PAGE_COUNT; i++) {
        lv_obj_t *t = ui_box(rail);
        lv_obj_set_size(t, UI_RAIL_W, NAV_H);
        lv_obj_set_pos(t, 0, NAV_Y0 + i * NAV_PITCH);
        lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(t, nav_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        g.nav_icon[i] = ui_label(t, &am_font_28, UI_C_MUTED, icons[i]);
        lv_obj_align(g.nav_icon[i], LV_ALIGN_TOP_MID, 0, PILL_DY + (PILL_H - 30) / 2);
        g.nav_text[i] = ui_label(t, &am_font_22, UI_C_MUTED, names[i]);
        lv_obj_align(g.nav_text[i], LV_ALIGN_TOP_MID, 0, PILL_DY + PILL_H + 6);
    }

    lv_obj_t *icons_col = ui_box(rail);
    lv_obj_set_flex_flow(icons_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(icons_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(icons_col, 16, 0);
    lv_obj_align(icons_col, LV_ALIGN_BOTTOM_MID, 0, -30);
    g.ic_wifi = ui_label(icons_col, &am_font_28, UI_C_DIM, LV_SYMBOL_WIFI);
    g.ic_up = ui_label(icons_col, &am_font_28, UI_C_DIM, LV_SYMBOL_UPLOAD);
    g.ic_sd = ui_label(icons_col, &am_font_28, UI_C_DIM, LV_SYMBOL_SD_CARD);
    nav_highlight(0);
}

static void rail_update(void)
{
    const ui_status_t *st = &g.st;
    char buf[8];
    if (st->app.time_synced) {
        ui_fmt_clock(buf, sizeof(buf), st->app.epoch, g.cfg.tz_min);
    } else {
        snprintf(buf, sizeof(buf), "--:--");
    }
    ui_set_text(g.clock, buf);

    lv_color_t c = UI_C_DIM;
    if (st->wifi == UI_WIFI_CONNECTED) {
        c = UI_C_TEXT;
    } else if (st->wifi == UI_WIFI_CONNECTING) {
        c = UI_C_FAIR;
    } else if (st->wifi == UI_WIFI_FAILED) {
        c = UI_C_BAD;
    }
    lv_obj_set_style_text_color(g.ic_wifi, c, 0);

    c = UI_C_DIM;
    if (g.cfg.upload_en && g.cfg.server_url[0]) {
        if (st->upload_last_status >= 200 && st->upload_last_status < 300) {
            c = UI_C_GOOD;
        } else if (st->upload_last_status != 0) {
            c = UI_C_BAD;
        }
    }
    lv_obj_set_style_text_color(g.ic_up, c, 0);

    c = UI_C_DIM;
    if (st->app.store_ok) {
        c = st->app.store_errors ? UI_C_BAD : UI_C_TEXT;
    }
    lv_obj_set_style_text_color(g.ic_sd, c, 0);
}

/* ── 页面 ── */
/* 某页即将出现（或要给它截图）：趋势页先按最新数据重画折线 */
static void page_enter(int idx)
{
    if (idx == AM_UI_PAGE_TREND) {
        ui_trend_update(&g.st, true);
    }
}

static void drag_end_check_cb(lv_timer_t *t)
{
    (void)t;
    g.drag_end_timer = NULL;
    if (ui_fx_drag_active() && !lv_obj_is_scrolling(g.pager)) {
        ui_fx_drag_end();
    }
}

static void pager_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SCROLL_BEGIN) {
        if (!g.prog_scroll) {
            ui_fx_drag_begin(g.pager, page_enter);
        }
        return;
    }
    if (code == LV_EVENT_SCROLL_END) {
        /* 手指松开后还有吸附动画，会再来一对 BEGIN/END；等这一轮事件处理完再看是否真的停了 */
        if (ui_fx_drag_active() && !g.drag_end_timer) {
            g.drag_end_timer = lv_timer_create(drag_end_check_cb, 0, NULL);
            lv_timer_set_repeat_count(g.drag_end_timer, 1);
        }
        return;
    }
    if (code != LV_EVENT_SCROLL) {
        return;
    }
    ui_fx_drag_update();
    int32_t y = lv_obj_get_scroll_y(g.pager);
    if (!g.sliding) {
        pill_at(y * 1000 / UI_PAGE_H); /* 指示块跟手 */
    }
    int idx = (int)((y + UI_PAGE_H / 2) / UI_PAGE_H);
    idx = idx < 0 ? 0 : (idx >= AM_UI_PAGE_COUNT ? AM_UI_PAGE_COUNT - 1 : idx);
    if (idx != g.cur) {
        g.cur = idx;
        nav_highlight(idx);
        page_enter(idx);
    }
}

static lv_obj_t *page_create(void)
{
    lv_obj_t *p = lv_obj_create(g.pager);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, UI_PAGE_W, UI_PAGE_H);
    /* 不透明底色：截图时空白处是背景色而不是黑色；也让 LVGL 能判断它挡住了后面的东西 */
    lv_obj_set_style_bg_color(p, UI_C_BG, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_SNAPPABLE);
    return p;
}

static void jump_to(int page)
{
    g.prog_scroll = true;
    lv_obj_scroll_to_y(g.pager, (int32_t)page * UI_PAGE_H, LV_ANIM_OFF);
    g.prog_scroll = false;
    if (page != g.cur) { /* 位置没变时不会有滚动事件 */
        g.cur = page;
        nav_highlight(page);
        page_enter(page);
    }
}

static void slide_progress(int32_t permille)
{
    pill_at(g.slide_from * 1000 + (g.slide_to - g.slide_from) * permille);
    if (permille >= 1000) {
        g.sliding = false;
    }
}

static void stop_drag(void)
{
    if (ui_fx_drag_active()) {
        lv_obj_stop_scroll_anim(g.pager);
        ui_fx_drag_end();
    }
}

void am_ui_goto(am_ui_page_t page, bool anim)
{
    if ((int)page < 0 || (int)page >= AM_UI_PAGE_COUNT) {
        return;
    }
    ui_fx_finish();
    stop_drag();
    int from = g.cur;
    if (anim && (int)page != from && !g.asleep) {
        page_enter(page);
        g.slide_from = from;
        g.slide_to = page;
        g.sliding = true;
        if (ui_fx_slide(from, (int)page, slide_progress)) {
            jump_to(page); /* 真实页面在遮罩下面直接就位 */
            return;
        }
        g.sliding = false;
    }
    jump_to(page);
    pill_at(page * 1000);
}

am_ui_page_t am_ui_current_page(void)
{
    return (am_ui_page_t)g.cur;
}

void am_ui_perf_log(bool on)
{
    ui_perf_live_log(on);
}

bool am_ui_asleep(void)
{
    return g.asleep;
}

void am_ui_show_trend(am_metric_t m, int range_idx, bool anim)
{
    ui_trend_select(m, range_idx, false);
    am_ui_goto(AM_UI_PAGE_TREND, anim);
}

void am_ui_open_wifi(void)
{
    ui_wifi_open();
}

/* ── 周期刷新 ── */
static void refresh_now(void)
{
    ui_backend_get_status(&g.st);
    rail_update();
    ui_home_update(&g.st);
    if (g.cur == AM_UI_PAGE_TREND) {
        ui_trend_update(&g.st, false);
    }
    ui_device_update(&g.st);
    ui_settings_update(&g.st);
    ui_ota_update(&g.st);
}

/* ── 主题 ── */
static bool want_dark(void)
{
    if (g.cfg.theme == 0) {
        return true;
    }
    if (g.cfg.theme == 1) {
        return false;
    }
    if (!g.st.app.time_synced) {
        return g_ui_pal.dark; /* 没对过时就不知道现在几点，保持不变 */
    }
    int h;
    am_civil_from_ts((uint32_t)((int64_t)g.st.app.epoch + (int64_t)g.cfg.tz_min * 60), NULL, NULL, NULL, &h, NULL,
                     NULL);
    return h < LIGHT_FROM_H || h >= LIGHT_TO_H;
}

static void build(void);

/* 删掉整套界面，按当前配色重新创建，并回到原来的页面 */
static void rebuild(void)
{
    int page = g.cur;
    am_metric_t metric;
    int range;
    ui_trend_current(&metric, &range);

    /* 动画里存着旧控件的指针，先全部停掉；背光直接落到应有的亮度 */
    lv_anim_delete_all();
    g.bl_shown = g.asleep ? 0 : g.cfg.brightness;
    ui_backend_set_backlight((uint8_t)g.bl_shown);
    g.sleep_cover = NULL;
    g.sliding = false;
    lv_obj_clean(lv_layer_top()); /* 提示、息屏遮罩 */
    lv_obj_clean(lv_display_get_screen_active(g.disp)); /* 页面和打开着的面板 */

    g.cur = 0;
    build();
    lv_obj_update_layout(lv_display_get_screen_active(g.disp));
    ui_trend_select(metric, range, false);
    am_ui_goto((am_ui_page_t)page, false);
    refresh_now();
    if (g.asleep) {
        sleep_cover_create();
    }
}

/* 旧界面截图 → 换配色重建 → 新界面截图 → 卷帘过渡 */
static void theme_apply(bool anim)
{
    bool dark = want_dark();
    if (dark == g_ui_pal.dark) {
        return;
    }
    ui_fx_finish();
    stop_drag();
    if (anim) {
        ui_fx_theme_prepare();
    }
    ui_palette_set(dark);
    rebuild();
    if (anim) {
        ui_fx_theme_run();
    }
}

static void theme_timer_cb(lv_timer_t *t)
{
    (void)t;
    theme_apply(true);
}

void ui_theme_changed(void)
{
    /* 这是在设置页控件的事件里调用的，不能当场删掉整套界面：放到下一轮定时器里做 */
    lv_timer_t *t = lv_timer_create(theme_timer_cb, 0, NULL);
    lv_timer_set_repeat_count(t, 1);
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    sleep_check();
    if (!g.asleep) {
        refresh_now();
    }
    if (g.cfg.theme == 2) {
        if (g.asleep) {
            theme_apply(false);
        } else if (lv_display_get_inactive_time(g.disp) >= AUTO_IDLE_MS && !sheet_open() && !ui_fx_busy()) {
            theme_apply(true);
        }
    }
}

static void build(void)
{
    /* 5 英寸 1280×720 约 294 ppi：按这个密度让默认主题把控件放大到适合手指的尺寸 */
    lv_display_set_dpi(g.disp, 260);
    lv_theme_t *th = lv_theme_default_init(g.disp, UI_C_ACCENT, UI_C_GOOD, g_ui_pal.dark, &am_font_28);
    lv_display_set_theme(g.disp, th);

    lv_obj_t *scr = lv_display_get_screen_active(g.disp);
    lv_obj_set_style_bg_color(scr, UI_C_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    g.pager = lv_obj_create(scr);
    lv_obj_remove_style_all(g.pager);
    lv_obj_set_size(g.pager, UI_PAGE_W, UI_PAGE_H);
    lv_obj_set_pos(g.pager, UI_RAIL_W, 0);
    lv_obj_set_flex_flow(g.pager, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(g.pager, LV_DIR_VER);
    /* 居中吸附：LVGL 9.4 在 SNAP_START 下不会把一次滑动限制在一页以内 */
    lv_obj_set_scroll_snap_y(g.pager, LV_SCROLL_SNAP_CENTER);
    lv_obj_set_scrollbar_mode(g.pager, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(g.pager, LV_OBJ_FLAG_SCROLL_ONE);
    lv_obj_add_event_cb(g.pager, pager_event_cb, LV_EVENT_ALL, NULL);

    ui_home_create(page_create());
    ui_trend_create(page_create());
    ui_device_create(page_create());
    ui_settings_create(page_create());

    rail_create(scr);
    ui_fx_init(g.pager, page_enter);
}

void am_ui_init(lv_display_t *disp)
{
    memset(&g, 0, sizeof(g));
    g.disp = disp;
    ui_backend_get_settings(&g.cfg);
    am_settings_sanitize(&g.cfg);
    ui_backend_get_status(&g.st);
    ui_palette_set(true);
    ui_palette_set(want_dark());
    ui_perf_init(disp);

    build();
    refresh_now();
    lv_timer_create(poll_cb, 500, NULL);

    /* 开机：背光从 0 渐亮 */
    g.bl_shown = 0;
    backlight_fade(g.cfg.brightness, UI_ANIM_SLOW);
}
