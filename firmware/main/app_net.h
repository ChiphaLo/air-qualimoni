/* 网络任务：Wi-Fi（经 ESP-Hosted 由板上的 ESP32-C5 提供）、网络对时、数据上传，以及设置的落盘。 */
#pragma once

#include "am_app.h"
#include "ui_backend.h"

typedef struct {
    ui_wifi_state_t wifi;
    int8_t rssi;
    char ssid[33];
    char ip[16];
    int upload_last_status;
    uint32_t upload_last_ok;
    uint32_t upload_sent;
} app_net_status_t;

void app_net_start(am_app_t *app);

/* 以下函数可在任意线程调用，立即返回 */
void app_net_get_status(app_net_status_t *out);
void app_net_settings_changed(void);
void app_net_scan_start(void);
int app_net_scan_result(ui_ap_t *out, int max); /* -1 = 还在扫 */
/* 在线升级（网络任务里进行）：查 GitHub 上的最新版本 / 下载安装。后者调用前要先 app_ota_claim(UI_OTA_ONLINE) */
void app_net_ota_check(void);
void app_net_ota_install(void);
