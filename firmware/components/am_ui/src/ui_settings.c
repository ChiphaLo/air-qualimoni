/* 设置页：显示、联网与上传、校准、维护；以及选择 Wi-Fi 的面板。 */
#include "ui_internal.h"

#define TEMP_STEP 10   /* 0.1 °C */
#define ALT_STEP 50    /* m */
#define ROW_H 64       /* 显示卡片里标题行的高度（左栏要放下显示和维护两张卡片） */
#define SEG_H 72

static const char *const s_off_map[] = {"1 分钟", "5 分钟", "30 分钟", "常亮", ""};
static const uint16_t s_off_s[] = {60, 300, 1800, 0};
static const char *const s_theme_map[] = {"深色", "浅色", "自动", ""};

static struct {
    lv_obj_t *wifi, *sw, *url, *token, *temp, *alt, *fan_lbl, *theme_seg;
    lv_obj_t *reboot_lbl;
    lv_timer_t *commit_timer, *reboot_timer;
    bool reboot_armed;
} s;

lv_obj_t *ui_settings_theme_seg(void)
{
    return s.theme_seg;
}

/* 连续点按时不必每一下都写闪存：停手 0.8 s 后再保存 */
static void commit_timer_cb(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    ui_cfg_commit();
}

static void commit_later(void)
{
    lv_timer_reset(s.commit_timer);
    lv_timer_resume(s.commit_timer);
}

static void values_refresh(void)
{
    const am_settings_t *cfg = ui_cfg();
    char buf[24];
    ui_set_text(s.wifi, cfg->wifi_ssid[0] ? cfg->wifi_ssid : "未设置");
    ui_set_text(s.url, cfg->server_url[0] ? cfg->server_url : "未设置");
    ui_set_text(s.token, cfg->token[0] ? "已设置" : "未设置");
    int t = cfg->temp_offset_centi;
    snprintf(buf, sizeof(buf), "%s%d.%d °C", t < 0 ? "-" : (t > 0 ? "+" : ""), (t < 0 ? -t : t) / 100,
             (t < 0 ? -t : t) % 100 / 10);
    ui_set_text(s.temp, buf);
    snprintf(buf, sizeof(buf), "%u m", (unsigned)cfg->altitude_m);
    ui_set_text(s.alt, buf);
}

/* ── 显示 ── */
static void bright_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target_obj(e);
    ui_cfg()->brightness = (uint8_t)lv_slider_get_value(slider);
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) {
        ui_backend_set_backlight(ui_cfg()->brightness); /* 拖动时实时预览 */
    } else {
        ui_cfg_commit();
    }
}

static void theme_cb(lv_event_t *e)
{
    uint32_t i = lv_buttonmatrix_get_selected_button(lv_event_get_target_obj(e));
    if (i <= 2 && i != ui_cfg()->theme) {
        ui_cfg()->theme = (uint8_t)i;
        ui_cfg_commit();
        ui_theme_changed();
    }
}

static void off_cb(lv_event_t *e)
{
    uint32_t i = lv_buttonmatrix_get_selected_button(lv_event_get_target_obj(e));
    if (i < sizeof(s_off_s) / sizeof(s_off_s[0])) {
        ui_cfg()->screen_off_s = s_off_s[i];
        ui_cfg_commit();
    }
}

/* ── 联网与上传 ── */
static void wifi_row_cb(lv_event_t *e)
{
    (void)e;
    ui_wifi_open();
}

static void upload_sw_cb(lv_event_t *e)
{
    ui_cfg()->upload_en = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    ui_cfg_commit();
}

static void url_done(const char *text, void *user_data)
{
    (void)user_data;
    am_settings_t *cfg = ui_cfg();
    snprintf(cfg->server_url, sizeof(cfg->server_url), "%s", text);
    ui_cfg_commit();
    values_refresh();
}

static void url_row_cb(lv_event_t *e)
{
    (void)e;
    const char *cur = ui_cfg()->server_url;
    ui_text_input("服务器地址", NULL, cur[0] ? cur : "http://", (int)sizeof(ui_cfg()->server_url) - 1, url_done, NULL);
}

static void token_done(const char *text, void *user_data)
{
    (void)user_data;
    am_settings_t *cfg = ui_cfg();
    snprintf(cfg->token, sizeof(cfg->token), "%s", text);
    ui_cfg_commit();
    values_refresh();
}

static void token_row_cb(lv_event_t *e)
{
    (void)e;
    ui_text_input("访问令牌", NULL, ui_cfg()->token, (int)sizeof(ui_cfg()->token) - 1, token_done, NULL);
}

/* ── 校准 ── */
static void step_cb(lv_event_t *e)
{
    intptr_t which = (intptr_t)lv_event_get_user_data(e); /* ±1 温度，±2 海拔 */
    am_settings_t *cfg = ui_cfg();
    if (which == 1 || which == -1) {
        int v = cfg->temp_offset_centi + (int)which * TEMP_STEP;
        cfg->temp_offset_centi = (int16_t)(v < -1000 ? -1000 : (v > 1000 ? 1000 : v));
    } else {
        int v = (int)cfg->altitude_m + (which > 0 ? ALT_STEP : -ALT_STEP);
        cfg->altitude_m = (uint16_t)(v < 0 ? 0 : (v > 5000 ? 5000 : v));
    }
    values_refresh();
    commit_later();
}

static lv_obj_t *stepper(lv_obj_t *card, const char *name, intptr_t which)
{
    lv_obj_t *row;
    lv_obj_t *val = ui_row(card, name, &row);
    lv_obj_set_height(row, 92);
    static const char *const sym[2] = {LV_SYMBOL_MINUS, LV_SYMBOL_PLUS};
    for (int i = 0; i < 2; i++) {
        lv_obj_t *b = ui_box(row);
        lv_obj_set_size(b, 72, 72);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(b, UI_C_CARD_PR, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        ui_make_pressable(b);
        lv_obj_set_style_bg_color(b, UI_C_LINE, LV_STATE_PRESSED);
        lv_obj_center(ui_label(b, &am_font_28, UI_C_TEXT, sym[i]));
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, i == 0 ? -252 : 0, 0);
        lv_obj_add_event_cb(b, step_cb, LV_EVENT_CLICKED, (void *)(i == 0 ? -which : which));
    }
    lv_obj_align(val, LV_ALIGN_RIGHT_MID, -90, 0);
    lv_obj_set_width(val, 150);
    lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_CENTER, 0);
    return val;
}

/* ── CO₂ 校准（SCD41 强制校准，结果存在传感器自己的 EEPROM 里） ── */
#define CO2_REF_PPM 430 /* 室外新鲜空气的参考浓度 */
/* 校准后读数不会立刻跳到 430：SCD41 的响应时间 τ63 约 60 s（数据手册表 1），修正量要 2–3 分钟才完全体现在读数上。
 * 这段时间按钮显示倒计时，免得用户看到 390 多就以为没校准好、又按一次 */
#define CO2_SETTLE_S 180

static struct {
    lv_obj_t *content, *val, *btn_lbl;
    int ready;     /* 按钮当前的样子：1 可校准，0 不可，-1 未设 */
    bool waiting;  /* 已发出请求，等结果；面板关了也照样等，结果用提示条告诉用户 */
    uint32_t seq;  /* 发出请求时的结果序号 */
    uint32_t done_up; /* 最近一次校准成功时的运行秒数；0 = 没有 */
} co;

/* 能否校准；buf 里是按钮上该显示的字 */
static bool co2_state(const ui_status_t *st, char *buf, size_t cap)
{
    if (co.done_up && st->app.uptime_s - co.done_up < CO2_SETTLE_S) {
        const uint32_t left = CO2_SETTLE_S - (st->app.uptime_s - co.done_up);
        snprintf(buf, cap, "读数过渡中 %u:%02u", (unsigned)(left / 60), (unsigned)(left % 60));
        return false;
    }
    if (st->app.sensor[AM_SENSOR_SCD41].state != AM_SS_OK) {
        snprintf(buf, cap, "SCD41 未就绪");
        return false;
    }
    if (st->app.co2_run_s < AM_FRC_WARMUP_S) {
        const uint32_t left = AM_FRC_WARMUP_S - st->app.co2_run_s;
        snprintf(buf, cap, "还需 %u:%02u", (unsigned)(left / 60), (unsigned)(left % 60));
        return false;
    }
    if (!st->app.co2_stable) {
        snprintf(buf, cap, "等待读数稳定");
        return false;
    }
    snprintf(buf, cap, "校准为 %d ppm", CO2_REF_PPM);
    return true;
}

static const char *co2_reason(am_frc_state_t r)
{
    return r == AM_FRC_TOO_EARLY   ? "需连续测量 3 分钟"
           : r == AM_FRC_NO_SENSOR ? "SCD41 未就绪"
           : r == AM_FRC_UNSTABLE  ? "读数还在变化，稍后再试"
                                   : "校准失败";
}

static void co2_go_cb(lv_event_t *e)
{
    (void)e;
    const ui_status_t *st = ui_status();
    char buf[32];
    if (co.waiting) {
        return;
    }
    if (!co2_state(st, buf, sizeof(buf))) {
        if (co.done_up && st->app.uptime_s - co.done_up < CO2_SETTLE_S) {
            ui_toast("刚校准过，读数还在过渡");
        } else {
            ui_toast(co2_reason(st->app.sensor[AM_SENSOR_SCD41].state != AM_SS_OK ? AM_FRC_NO_SENSOR
                                : st->app.co2_run_s < AM_FRC_WARMUP_S             ? AM_FRC_TOO_EARLY
                                                                                  : AM_FRC_UNSTABLE));
        }
        return;
    }
    co.seq = st->app.co2_frc.seq;
    co.waiting = true;
    ui_backend_co2_calibrate(CO2_REF_PPM);
    ui_set_text(co.btn_lbl, "校准中");
}

static void co2_refresh(const ui_status_t *st)
{
    char buf[48];
    if (co.waiting && st->app.co2_frc.seq != co.seq) {
        const am_frc_t *r = &st->app.co2_frc;
        co.waiting = false;
        if (r->state == AM_FRC_OK) {
            snprintf(buf, sizeof(buf), "CO2 已按 %u ppm 校准，修正 %+d ppm", (unsigned)r->target_ppm, r->correction_ppm);
            ui_backend_log(buf);
            snprintf(buf, sizeof(buf), "已校准，修正 %+d ppm", r->correction_ppm);
            ui_toast(buf);
            co.done_up = st->app.uptime_s ? st->app.uptime_s : 1; /* 面板留着，让用户看读数走到 430 */
        } else {
            ui_toast(co2_reason(r->state));
        }
    }
    if (!co.content) {
        return;
    }
    if (st->app.values.valid & AM_BIT(AM_M_CO2)) {
        snprintf(buf, sizeof(buf), "%.0f", (double)st->app.values.v[AM_M_CO2]);
    } else {
        snprintf(buf, sizeof(buf), "--");
    }
    ui_set_text(co.val, buf);
    if (co.waiting) {
        return;
    }
    const int ready = co2_state(st, buf, sizeof(buf));
    ui_set_text(co.btn_lbl, buf);
    if (ready != co.ready) {
        co.ready = ready;
        lv_obj_set_style_text_color(co.btn_lbl, ready ? UI_C_ACCENT : UI_C_DIM, 0);
    }
}

static void co2_deleted_cb(lv_event_t *e)
{
    (void)e;
    co.content = co.val = co.btn_lbl = NULL;
}

static void co2_open_cb(lv_event_t *e)
{
    (void)e;
    if (co.content) {
        return;
    }
    co.content = ui_sheet_open("CO₂ 校准");
    lv_obj_add_event_cb(co.content, co2_deleted_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *num = ui_box(co.content);
    lv_obj_set_flex_flow(num, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(num, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(num, 14, 0);
    lv_obj_align(num, LV_ALIGN_TOP_MID, 0, 90);
    co.val = ui_label(num, &am_font_num_56, UI_C_TEXT, "--");
    lv_obj_t *unit = ui_label(num, &am_font_28, UI_C_MUTED, "ppm");
    lv_obj_set_style_pad_bottom(unit, 8, 0);

    lv_obj_t *hint = ui_label(co.content, &am_font_28, UI_C_MUTED, "在室外或通风良好处放置 3 分钟以上，读数稳定后校准");
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 220);

    lv_obj_t *btn = ui_button(co.content, "", co2_go_cb, NULL);
    lv_obj_set_style_pad_hor(btn, 64, 0);
    lv_obj_set_style_pad_ver(btn, 26, 0);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 330);
    co.btn_lbl = lv_obj_get_child(btn, 0);
    co.ready = -1;
    co2_refresh(ui_status());
}


/* ── 维护 ── */
static void fan_cb(lv_event_t *e)
{
    (void)e;
    if (ui_status()->app.fan_cleaning) {
        return;
    }
    if (ui_status()->app.sensor[AM_SENSOR_SPS30].state != AM_SS_OK) {
        ui_toast("SPS30 未就绪");
        return;
    }
    ui_backend_fan_clean();
    ui_toast("开始清洁，约 10 秒");
}

/* 重启：防误触，3 秒内再按一次才真的重启 */
#define REBOOT_CONFIRM_MS 3000

static void reboot_disarm(void)
{
    s.reboot_armed = false;
    lv_timer_pause(s.reboot_timer);
    ui_set_text(s.reboot_lbl, "重启");
    lv_obj_set_style_text_color(s.reboot_lbl, UI_C_ACCENT, 0);
}

static void reboot_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    reboot_disarm();
}

static void reboot_cb(lv_event_t *e)
{
    (void)e;
    if (!s.reboot_armed) {
        s.reboot_armed = true;
        ui_set_text(s.reboot_lbl, "再按一次重启");
        lv_obj_set_style_text_color(s.reboot_lbl, UI_C_BAD, 0);
        lv_timer_reset(s.reboot_timer);
        lv_timer_resume(s.reboot_timer);
        return;
    }
    lv_timer_pause(s.reboot_timer);
    if (!lv_timer_get_paused(s.commit_timer)) {
        lv_timer_pause(s.commit_timer);
        ui_cfg_commit(); /* 刚改的设置先交出去，后端重启前会落盘 */
    }
    ui_set_text(s.reboot_lbl, "正在重启");
    lv_obj_set_style_text_color(s.reboot_lbl, UI_C_DIM, 0);
    ui_backend_restart();
}

/* 页面被删（切换主题时整套界面重建）：没保存的改动立即保存，定时器一起删掉 */
static void page_deleted_cb(lv_event_t *e)
{
    (void)e;
    if (!lv_timer_get_paused(s.commit_timer)) {
        ui_cfg_commit();
    }
    lv_timer_delete(s.commit_timer);
    lv_timer_delete(s.reboot_timer);
    memset(&s, 0, sizeof(s));
}

void ui_settings_create(lv_obj_t *page)
{
    const am_settings_t *cfg = ui_cfg();
    lv_obj_t *left, *right;
    ui_page_columns(page, &left, &right);
    s.commit_timer = lv_timer_create(commit_timer_cb, 800, NULL);
    lv_timer_pause(s.commit_timer);
    s.reboot_timer = lv_timer_create(reboot_timer_cb, REBOOT_CONFIRM_MS, NULL);
    lv_timer_pause(s.reboot_timer);
    lv_obj_add_event_cb(page, page_deleted_cb, LV_EVENT_DELETE, NULL);

    /* 左栏：显示、维护；右栏：联网与上传、校准 */
    lv_obj_t *card = ui_list_card(left);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_t *row;
    ui_row(card, "亮度", &row);
    lv_obj_set_height(row, ROW_H);
    lv_obj_t *slider = lv_slider_create(card);
    lv_obj_set_size(slider, lv_pct(94), 18);
    lv_obj_set_style_margin_hor(slider, 18, 0);
    lv_obj_set_style_margin_bottom(slider, 22, 0);
    lv_obj_set_style_bg_color(slider, UI_C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, UI_C_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, UI_C_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 14, LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 28);
    lv_slider_set_range(slider, 10, 100);
    lv_slider_set_value(slider, cfg->brightness, LV_ANIM_OFF);
    lv_obj_add_event_cb(slider, bright_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, bright_cb, LV_EVENT_RELEASED, NULL);
    ui_row(card, "自动息屏", &row);
    lv_obj_set_height(row, ROW_H);
    uint32_t off_idx = 3;
    for (uint32_t i = 0; i < 4; i++) {
        if (s_off_s[i] == cfg->screen_off_s) {
            off_idx = i;
        }
    }
    lv_obj_t *seg = ui_segmented(card, s_off_map, off_idx);
    lv_obj_set_size(seg, lv_pct(100), SEG_H);
    lv_obj_set_style_bg_color(seg, UI_C_BG, 0);
    lv_obj_set_style_margin_bottom(seg, 10, 0);
    lv_obj_add_event_cb(seg, off_cb, LV_EVENT_VALUE_CHANGED, NULL);
    ui_row(card, "主题", &row);
    lv_obj_set_height(row, ROW_H);
    seg = ui_segmented(card, s_theme_map, cfg->theme <= 2 ? cfg->theme : 0);
    s.theme_seg = seg;
    lv_obj_set_size(seg, lv_pct(100), SEG_H);
    lv_obj_set_style_bg_color(seg, UI_C_BG, 0);
    lv_obj_set_style_margin_bottom(seg, 10, 0);
    lv_obj_add_event_cb(seg, theme_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 联网与上传 */
    card = ui_list_card(right);
    s.wifi = ui_nav_row(card, "Wi-Fi", wifi_row_cb);
    lv_obj_t *dummy = ui_row(card, "数据上传", &row);
    lv_obj_add_flag(dummy, LV_OBJ_FLAG_HIDDEN);
    s.sw = lv_switch_create(row);
    lv_obj_set_size(s.sw, 104, 56);
    lv_obj_align(s.sw, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(s.sw, UI_C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s.sw, UI_C_ACCENT, LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (cfg->upload_en) {
        lv_obj_add_state(s.sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(s.sw, upload_sw_cb, LV_EVENT_VALUE_CHANGED, NULL);
    s.url = ui_nav_row(card, "服务器", url_row_cb);
    s.token = ui_nav_row(card, "令牌", token_row_cb);

    /* 校准 */
    card = ui_list_card(right);
    s.temp = stepper(card, "温度校准", 1);
    s.alt = stepper(card, "海拔", 2);
    lv_obj_add_flag(ui_row(card, "CO₂ 校准", &row), LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(row, 92);
    lv_obj_align(ui_button(row, "校准", co2_open_cb, NULL), LV_ALIGN_RIGHT_MID, 0, 0);

    /* 维护 */
    card = ui_list_card(left);
    dummy = ui_row(card, "风扇清洁", &row);
    lv_obj_add_flag(dummy, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(row, 84);
    lv_obj_t *btn = ui_button(row, "开始", fan_cb, NULL);
    lv_obj_align(btn, LV_ALIGN_RIGHT_MID, 0, 0);
    s.fan_lbl = lv_obj_get_child(btn, 0);
    dummy = ui_row(card, "重启设备", &row);
    lv_obj_add_flag(dummy, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(row, 84);
    btn = ui_button(row, "重启", reboot_cb, NULL);
    lv_obj_align(btn, LV_ALIGN_RIGHT_MID, 0, 0);
    s.reboot_lbl = lv_obj_get_child(btn, 0);

    values_refresh();
}

void ui_settings_update(const ui_status_t *st)
{
    ui_set_text(s.fan_lbl, st->app.fan_cleaning ? "清洁中" : "开始");
    co2_refresh(st);
}

/* ───────── Wi-Fi 面板 ───────── */
#define WIFI_MAX_AP 12 /* 两栏各 6 行，一屏放下，不用滚动 */
#define AP_W ((UI_W - 2 * UI_PAD - UI_GAP) / 2)
#define AP_H 84

static struct {
    lv_obj_t *content, *list, *spinner, *msg;
    lv_timer_t *timer;
    ui_ap_t ap[WIFI_MAX_AP];
    int n;
    int sel;
} wf;

static void wifi_connect(const char *ssid, const char *pass)
{
    am_settings_t *cfg = ui_cfg();
    snprintf(cfg->wifi_ssid, sizeof(cfg->wifi_ssid), "%s", ssid);
    snprintf(cfg->wifi_pass, sizeof(cfg->wifi_pass), "%s", pass);
    ui_cfg_commit();
    values_refresh();
    ui_toast("正在连接");
    if (wf.content) {
        ui_sheet_close(wf.content);
    }
}

static void wifi_pass_done(const char *text, void *user_data)
{
    (void)user_data;
    if (wf.sel >= 0 && wf.sel < wf.n) {
        wifi_connect(wf.ap[wf.sel].ssid, text);
    }
}

static void wifi_ap_cb(lv_event_t *e)
{
    wf.sel = (int)(intptr_t)lv_event_get_user_data(e);
    if (wf.sel < 0 || wf.sel >= wf.n) {
        return;
    }
    if (wf.ap[wf.sel].secure) {
        char hint[48];
        snprintf(hint, sizeof(hint), LV_SYMBOL_WIFI "  %s", wf.ap[wf.sel].ssid);
        ui_text_input("输入密码", hint, "", (int)sizeof(ui_cfg()->wifi_pass) - 1, wifi_pass_done, NULL);
    } else {
        wifi_connect(wf.ap[wf.sel].ssid, "");
    }
}

static void wifi_scan_start(void)
{
    lv_obj_clean(wf.list);
    lv_obj_remove_flag(wf.spinner, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(wf.msg, LV_OBJ_FLAG_HIDDEN);
    wf.n = 0;
    ui_backend_wifi_scan();
    lv_timer_resume(wf.timer);
}

static void wifi_rescan_cb(lv_event_t *e)
{
    (void)e;
    wifi_scan_start();
}

static void wifi_poll_cb(lv_timer_t *timer)
{
    int n = ui_backend_wifi_scan_result(wf.ap, WIFI_MAX_AP);
    if (n < 0) {
        return;
    }
    lv_timer_pause(timer);
    wf.n = n;
    lv_obj_add_flag(wf.spinner, LV_OBJ_FLAG_HIDDEN);
    if (n == 0) {
        lv_obj_remove_flag(wf.msg, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const ui_status_t *st = ui_status();
    for (int i = 0; i < n; i++) {
        lv_obj_t *row = ui_box(wf.list);
        lv_obj_set_size(row, AP_W, AP_H);
        lv_obj_set_style_radius(row, 20, 0);
        lv_obj_set_style_pad_hor(row, 20, 0);
        lv_obj_set_style_bg_color(row, UI_C_CARD, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        ui_make_pressable(row);
        lv_obj_add_event_cb(row, wifi_ap_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        bool current = st->wifi == UI_WIFI_CONNECTED && strcmp(st->ssid, wf.ap[i].ssid) == 0;
        lv_color_t sig = wf.ap[i].rssi >= -65 ? UI_C_TEXT : (wf.ap[i].rssi >= -78 ? UI_C_MUTED : UI_C_DIM);
        lv_obj_align(ui_label(row, &am_font_28, sig, LV_SYMBOL_WIFI), LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t *name = ui_label(row, &am_font_28, current ? UI_C_ACCENT : UI_C_TEXT, wf.ap[i].ssid);
        lv_obj_set_size(name, AP_W - 2 * 20 - 60 - 48, lv_font_get_line_height(&am_font_28));
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 60, 0);
        const char *mark = current ? LV_SYMBOL_OK : (wf.ap[i].secure ? UI_SYM_LOCK : "");
        lv_obj_align(ui_label(row, &am_font_22, current ? UI_C_ACCENT : UI_C_DIM, mark), LV_ALIGN_RIGHT_MID, 0, 0);
    }
}

static void wifi_deleted_cb(lv_event_t *e)
{
    (void)e;
    lv_timer_delete(wf.timer);
    memset(&wf, 0, sizeof(wf));
}

void ui_wifi_close(void)
{
    if (wf.content) {
        ui_sheet_close(wf.content);
    }
}

void ui_wifi_open(void)
{
    if (wf.content) {
        return;
    }
    wf.content = ui_sheet_open("选择网络");
    lv_obj_add_event_cb(wf.content, wifi_deleted_cb, LV_EVENT_DELETE, NULL);

    wf.list = ui_box(wf.content);
    lv_obj_set_size(wf.list, UI_W - 2 * UI_PAD, lv_pct(100));
    lv_obj_align(wf.list, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_flex_flow(wf.list, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(wf.list, 12, 0);
    lv_obj_set_style_pad_column(wf.list, UI_GAP, 0);

    wf.spinner = lv_spinner_create(wf.content);
    lv_obj_set_size(wf.spinner, 96, 96);
    lv_obj_align(wf.spinner, LV_ALIGN_CENTER, 0, -80);
    lv_obj_set_style_arc_width(wf.spinner, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_width(wf.spinner, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(wf.spinner, UI_C_CARD, LV_PART_MAIN);
    lv_obj_set_style_arc_color(wf.spinner, UI_C_ACCENT, LV_PART_INDICATOR);

    wf.msg = ui_label(wf.content, &am_font_28, UI_C_MUTED, "没有找到网络");
    lv_obj_align(wf.msg, LV_ALIGN_CENTER, 0, -80);

    ui_button(ui_sheet_header(wf.content), LV_SYMBOL_REFRESH "  重新扫描", wifi_rescan_cb, NULL);

    wf.timer = lv_timer_create(wifi_poll_cb, 300, NULL);
    wifi_scan_start();
}
