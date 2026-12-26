/* ui_backend.h 的固件实现。这些函数都在 LVGL 任务里被调用，只读写带锁的内存状态，
 * 耗时的事（写闪存、Wi-Fi、I2C）分别交给网络任务和采集任务。 */
#include "ui_backend_esp.h"

#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "am_clock.h"
#include "app.h"
#include "app_net.h"
#include "app_ota.h"
#include "app_settings.h"
#include "board.h"
#include "ui_backend.h"

static am_app_t *s_app;

void ui_backend_esp_init(am_app_t *app)
{
    s_app = app;
}

void ui_backend_get_status(ui_status_t *out)
{
    memset(out, 0, sizeof(*out));
    am_app_get_status(s_app, &out->app);

    app_net_status_t net;
    app_net_get_status(&net);
    out->wifi = net.wifi;
    out->rssi = net.rssi;
    memcpy(out->ssid, net.ssid, sizeof(out->ssid));
    memcpy(out->ip, net.ip, sizeof(out->ip));
    out->upload_last_status = net.upload_last_status;
    out->upload_last_ok = net.upload_last_ok;
    out->upload_sent = net.upload_sent;

    out->fw_version = app_fw_version();
    out->device_id = app_device_id();
    app_ota_get(&out->ota);
}

int ui_backend_get_series(am_metric_t m, uint32_t span_s, float *out, int n)
{
    return am_app_series(s_app, m, span_s, out, n);
}

void ui_backend_get_stats(am_metric_t m, uint32_t span_s, int n, am_stats_t *out)
{
    am_app_stats(s_app, m, span_s, n, out);
}

void ui_backend_get_settings(am_settings_t *out)
{
    app_settings_get(out);
}

void ui_backend_apply_settings(const am_settings_t *in)
{
    app_settings_set(in);
    am_app_set_calibration(s_app, (float)in->temp_offset_centi / 100.f, in->altitude_m);
    app_net_settings_changed(); /* 网络任务负责落盘，并在 Wi-Fi 或服务器有变化时重新连接 */
}

void ui_backend_set_backlight(uint8_t percent)
{
    board_backlight_set(percent);
}

void ui_backend_fan_clean(void)
{
    am_app_request_fan_clean(s_app);
}

void ui_backend_co2_calibrate(uint16_t target_ppm)
{
    am_app_request_co2_calibration(s_app, target_ppm);
}

/* 等界面把“正在重启”画出来，再把设置和时间写进闪存；卡上的记录每条写完就关文件，不用另外处理 */
static void restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(300));
    app_settings_flush();
    app_ota_confirm();
    if (am_clock_synced()) {
        app_state_set_u32(APP_KEY_TIME, am_clock_now());
    }
    ESP_LOGW("ui", "重启");
    board_backlight_set(0);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

void ui_backend_restart(void)
{
    static bool started;
    if (!started) {
        started = true;
        xTaskCreate(restart_task, "restart", 4096, NULL, 5, NULL);
    }
}

void ui_backend_wifi_scan(void)
{
    app_net_scan_start();
}

void ui_backend_ota_check(void)
{
    app_ota_sd_probe();
    app_net_ota_check();
}

void ui_backend_ota_start(ui_ota_src_t src)
{
    if (!app_ota_claim(src)) {
        return;
    }
    if (src == UI_OTA_SD) {
        app_ota_sd_install();
    } else {
        app_net_ota_install();
    }
}

void ui_backend_ota_lan(bool on)
{
    app_ota_lan(on);
}

int ui_backend_wifi_scan_result(ui_ap_t *out, int max)
{
    return app_net_scan_result(out, max);
}

int64_t ui_backend_time_us(void)
{
    return esp_timer_get_time();
}

void ui_backend_log(const char *line)
{
    ESP_LOGI("ui", "%s", line);
}

/* 合成层：直接转给显示驱动（ui_tex_t 与 board_tex_t 是同一个对象） */
ui_tex_t *ui_comp_tex_new(int32_t w, int32_t h)
{
    return (ui_tex_t *)board_comp_tex_new(w, h);
}

void ui_comp_tex_free(ui_tex_t *t)
{
    board_comp_tex_free((board_tex_t *)t);
}

bool ui_comp_tex_grab(ui_tex_t *t, int32_t x, int32_t y)
{
    return board_comp_tex_grab((board_tex_t *)t, x, y);
}

bool ui_comp_tex_load(ui_tex_t *t, const lv_draw_buf_t *img)
{
    return board_comp_tex_load((board_tex_t *)t, img->data, img->header.stride, (int32_t)img->header.w,
                               (int32_t)img->header.h);
}

void ui_comp_set(const lv_area_t *win, const ui_comp_layer_t *layers, int n, lv_color_t fill)
{
    board_comp_layer_t l[3];
    n = n > 3 ? 3 : n;
    for (int i = 0; i < n; i++) {
        l[i] = (board_comp_layer_t){(board_tex_t *)layers[i].tex, layers[i].x, layers[i].y};
    }
    board_comp_set(win, l, n, fill);
}
