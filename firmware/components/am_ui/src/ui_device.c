/* 设备页：四颗传感器的状态，以及联网、上传、存储和系统信息。 */
#include "ui_internal.h"

static const struct {
    const char *model;
    const char *what;
} s_sensor[AM_SENSOR_COUNT] = {
    [AM_SENSOR_SPS30] = {"SPS30", "颗粒物"},
    [AM_SENSOR_SCD41] = {"SCD41", "二氧化碳"},
    [AM_SENSOR_SHT40] = {"SHT40", "温湿度"},
    [AM_SENSOR_SGP41] = {"SGP41", "VOC / NOx"},
};

static struct {
    struct {
        lv_obj_t *dot, *state;
        ui_color_t col;
    } sensor[AM_SENSOR_COUNT];
    lv_obj_t *wifi, *ip, *rssi, *upload, *sent, *sd, *id, *fw, *uptime;
} d;

static void fw_row_cb(lv_event_t *e)
{
    (void)e;
    ui_ota_open();
}

void ui_device_create(lv_obj_t *page)
{
    lv_obj_t *left, *right;
    ui_page_columns(page, &left, &right);

    /* 左栏：传感器、本机；右栏：联网、上传与存储 */
    lv_obj_t *card = ui_list_card(left);
    for (int i = 0; i < AM_SENSOR_COUNT; i++) {
        lv_obj_t *row = ui_box(card);
        lv_obj_set_size(row, lv_pct(100), 84);
        lv_obj_t *model = ui_label(row, &am_font_28, UI_C_TEXT, s_sensor[i].model);
        lv_obj_align(model, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_align(ui_label(row, &am_font_22, UI_C_MUTED, s_sensor[i].what), LV_ALIGN_LEFT_MID, 124, 2);
        d.sensor[i].dot = ui_box(row);
        lv_obj_set_size(d.sensor[i].dot, 16, 16);
        lv_obj_set_style_radius(d.sensor[i].dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(d.sensor[i].dot, LV_OPA_COVER, 0);
        lv_obj_align(d.sensor[i].dot, LV_ALIGN_RIGHT_MID, 0, 0);
        ui_color_init(&d.sensor[i].col, d.sensor[i].dot, ui_apply_bg);
        d.sensor[i].state = ui_label(row, &am_font_28, UI_C_TEXT, "");
        lv_obj_align(d.sensor[i].state, LV_ALIGN_RIGHT_MID, -34, 0);
    }

    card = ui_list_card(right);
    d.wifi = ui_row(card, "Wi-Fi", NULL);
    d.ip = ui_row(card, "IP 地址", NULL);
    d.rssi = ui_row(card, "信号", NULL);

    card = ui_list_card(right);
    d.upload = ui_row(card, "上传", NULL);
    d.sent = ui_row(card, "已上传", NULL);
    d.sd = ui_row(card, "存储卡", NULL);

    card = ui_list_card(left);
    d.id = ui_row(card, "设备编号", NULL);
    d.fw = ui_nav_row(card, "固件", fw_row_cb);
    d.uptime = ui_row(card, "已运行", NULL);
}

static void set_right(lv_obj_t *label, const char *text)
{
    ui_set_text(label, text);
    lv_obj_align(label, LV_ALIGN_RIGHT_MID, lv_obj_get_x_aligned(label), 0);
}

const char *ui_sensor_model(am_sensor_id_t id)
{
    return s_sensor[id].model;
}

bool ui_sensor_state(const ui_status_t *st, am_sensor_id_t id, const char **text, lv_color_t *c)
{
    const am_sensor_status_t *ss = &st->app.sensor[id];
    const char *t = "未连接";
    lv_color_t col = UI_C_DIM;
    bool fault = false;
    switch (ss->state) {
    case AM_SS_WARMUP:
        t = "预热中";
        col = UI_C_FAIR;
        break;
    case AM_SS_OK:
        t = "正常";
        col = UI_C_GOOD;
        break;
    case AM_SS_ERROR:
        t = "通信故障";
        col = UI_C_BAD;
        fault = true;
        break;
    case AM_SS_BAD_DATA:
        t = "数据异常";
        col = UI_C_BAD;
        fault = true;
        break;
    default:
        break;
    }
    if (st->app.bus_fault && (ss->state == AM_SS_ERROR || ss->state == AM_SS_ABSENT)) {
        t = "总线故障";
        col = UI_C_BAD;
        fault = true;
    }
    if (id == AM_SENSOR_SPS30 && (ss->state == AM_SS_OK || ss->state == AM_SS_BAD_DATA)) {
        if (st->app.fan_cleaning) {
            t = "清洁中";
            col = UI_C_ACCENT;
            fault = false;
        } else if (ss->dev_status & AM_SPS30_STATUS_FAN) {
            t = "风扇故障";
            col = UI_C_BAD;
            fault = true;
        } else if (ss->dev_status & AM_SPS30_STATUS_LASER) {
            t = "激光故障";
            col = UI_C_BAD;
            fault = true;
        } else if (ss->dev_status & AM_SPS30_STATUS_SPEED) {
            t = "风速异常";
            col = UI_C_POOR;
            fault = true;
        }
    }
    *text = t;
    if (c) {
        *c = col;
    }
    return fault;
}

void ui_device_update(const ui_status_t *st)
{
    char buf[64];
    for (int i = 0; i < AM_SENSOR_COUNT; i++) {
        const char *text;
        lv_color_t c;
        (void)ui_sensor_state(st, (am_sensor_id_t)i, &text, &c);
        set_right(d.sensor[i].state, text);
        ui_color_set(&d.sensor[i].col, c);
    }

    const am_settings_t *cfg = ui_cfg();
    switch (st->wifi) {
    case UI_WIFI_CONNECTED:
        set_right(d.wifi, st->ssid);
        break;
    case UI_WIFI_CONNECTING:
        set_right(d.wifi, "正在连接");
        break;
    case UI_WIFI_FAILED:
        set_right(d.wifi, "连接失败");
        break;
    default:
        set_right(d.wifi, cfg->wifi_ssid[0] ? "未连接" : "未设置");
        break;
    }
    bool online = st->wifi == UI_WIFI_CONNECTED;
    set_right(d.ip, online ? st->ip : "--");
    if (online) {
        snprintf(buf, sizeof(buf), "%d dBm", (int)st->rssi);
    } else {
        snprintf(buf, sizeof(buf), "--");
    }
    set_right(d.rssi, buf);

    if (!cfg->upload_en || !cfg->server_url[0]) {
        snprintf(buf, sizeof(buf), "%s", cfg->upload_en ? "未设置服务器" : "已关闭");
    } else if (st->upload_last_status >= 200 && st->upload_last_status < 300) {
        char when[8];
        ui_fmt_clock(when, sizeof(when), st->upload_last_ok, cfg->tz_min);
        snprintf(buf, sizeof(buf), "已同步 %s", when);
    } else if (!online) {
        snprintf(buf, sizeof(buf), "等待网络");
    } else if (st->upload_last_status == 0) {
        snprintf(buf, sizeof(buf), "等待数据");
    } else if (st->upload_last_status < 0) {
        snprintf(buf, sizeof(buf), "连不上服务器");
    } else {
        snprintf(buf, sizeof(buf), "服务器返回 %d", st->upload_last_status);
    }
    set_right(d.upload, buf);
    snprintf(buf, sizeof(buf), "%u 条", (unsigned)st->upload_sent);
    set_right(d.sent, buf);

    if (!st->app.store_ok) {
        snprintf(buf, sizeof(buf), "未检测到");
    } else if (st->app.store_errors) {
        snprintf(buf, sizeof(buf), "写入出错 %u 次", (unsigned)st->app.store_errors);
    } else {
        snprintf(buf, sizeof(buf), "已写入 %u 条", (unsigned)st->app.store_written);
    }
    set_right(d.sd, buf);

    set_right(d.id, st->device_id ? st->device_id : "--");
    if (st->ota.online.newer) {
        snprintf(buf, sizeof(buf), "有新版本 %s", st->ota.online.ver);
        ui_set_text(d.fw, buf);
    } else {
        ui_set_text(d.fw, st->fw_version ? st->fw_version : "--");
    }
    lv_obj_set_style_text_color(d.fw, st->ota.online.newer ? UI_C_ACCENT : UI_C_TEXT, 0);
    unsigned up = (unsigned)st->app.uptime_s;
    if (up >= 86400u) {
        snprintf(buf, sizeof(buf), "%u 天 %u 小时", up / 86400u, up % 86400u / 3600u);
    } else if (up >= 3600u) {
        snprintf(buf, sizeof(buf), "%u 小时 %u 分", up / 3600u, up % 3600u / 60u);
    } else {
        snprintf(buf, sizeof(buf), "%u 分钟", up / 60u);
    }
    set_right(d.uptime, buf);
}
