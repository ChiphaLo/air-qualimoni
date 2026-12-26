#include "app_settings.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#define NS "airmon"
#define KEY_CFG "cfg"
#define KEY_CFG_VER "cfg_ver"
#define KEY_PROV "prov_id"
#define CFG_VER 2 /* am_settings_t 的布局有变化时加一，旧设置作废（2：加了界面主题） */

static const char *TAG = "settings";

static SemaphoreHandle_t s_lock;
static am_settings_t s_cfg;
static bool s_dirty;
static bool s_nvs_ok;

static void copy_str(char *dst, size_t cap, const char *src)
{
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = '\0';
}

/* 出厂预置：编译时给了 AM_PROVISION_ID、且与设备上记下的不同，就把非空的 Wi-Fi / 上传预置值写进设置（只做一次） */
static void provision(void)
{
    const char *id = CONFIG_AM_PROVISION_ID;
    nvs_handle_t h;
    if (!id[0] || nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    char cur[40] = "";
    size_t len = sizeof(cur);
    if (nvs_get_str(h, KEY_PROV, cur, &len) != ESP_OK || strcmp(cur, id) != 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (CONFIG_AM_DEFAULT_WIFI_SSID[0]) {
            copy_str(s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid), CONFIG_AM_DEFAULT_WIFI_SSID);
            copy_str(s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass), CONFIG_AM_DEFAULT_WIFI_PASSWORD);
        }
        if (CONFIG_AM_DEFAULT_SERVER_URL[0]) {
            copy_str(s_cfg.server_url, sizeof(s_cfg.server_url), CONFIG_AM_DEFAULT_SERVER_URL);
        }
        if (CONFIG_AM_DEFAULT_TOKEN[0]) {
            copy_str(s_cfg.token, sizeof(s_cfg.token), CONFIG_AM_DEFAULT_TOKEN);
        }
        am_settings_sanitize(&s_cfg);
        s_dirty = true;
        xSemaphoreGive(s_lock);
        app_settings_flush();
        if (nvs_set_str(h, KEY_PROV, id) == ESP_OK && nvs_commit(h) == ESP_OK) {
            ESP_LOGW(TAG, "已写入预置设置（%s）", id);
        }
    }
    nvs_close(h);
}

esp_err_t app_settings_init(void)
{
    s_lock = xSemaphoreCreateMutex();

    am_settings_defaults(&s_cfg);
    copy_str(s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid), CONFIG_AM_DEFAULT_WIFI_SSID);
    copy_str(s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass), CONFIG_AM_DEFAULT_WIFI_PASSWORD);
    copy_str(s_cfg.server_url, sizeof(s_cfg.server_url), CONFIG_AM_DEFAULT_SERVER_URL);
    copy_str(s_cfg.token, sizeof(s_cfg.token), CONFIG_AM_DEFAULT_TOKEN);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 分区需要重建（%s）", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 不可用（%s），设置不会保存", esp_err_to_name(err));
        return err;
    }
    s_nvs_ok = true;

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        am_settings_t saved;
        size_t len = sizeof(saved);
        uint8_t ver = 0;
        if (nvs_get_u8(h, KEY_CFG_VER, &ver) == ESP_OK && ver == CFG_VER &&
            nvs_get_blob(h, KEY_CFG, &saved, &len) == ESP_OK && len == sizeof(saved)) {
            s_cfg = saved;
        }
        nvs_close(h);
    }
    am_settings_sanitize(&s_cfg);
    provision();
    ESP_LOGI(TAG, "上传地址：%s，令牌%s", s_cfg.server_url[0] ? s_cfg.server_url : "未设置",
             s_cfg.token[0] ? "已设置" : "未设置");
    return ESP_OK;
}

void app_settings_get(am_settings_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

void app_settings_set(const am_settings_t *in)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (memcmp(&s_cfg, in, sizeof(s_cfg)) != 0) {
        s_cfg = *in;
        am_settings_sanitize(&s_cfg);
        s_dirty = true;
    }
    xSemaphoreGive(s_lock);
}

void app_settings_flush(void)
{
    am_settings_t snap;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool dirty = s_dirty;
    s_dirty = false;
    snap = s_cfg;
    xSemaphoreGive(s_lock);
    if (!dirty || !s_nvs_ok) {
        return;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, KEY_CFG, &snap, sizeof(snap));
        if (err == ESP_OK) {
            err = nvs_set_u8(h, KEY_CFG_VER, CFG_VER);
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        /* 不自动重试：闪存出问题时反复擦写没有意义，下次改设置时会再写一次 */
        ESP_LOGE(TAG, "保存设置失败: %s", esp_err_to_name(err));
    }
}

uint32_t app_state_get_u32(const char *key, uint32_t def)
{
    uint32_t v = def;
    nvs_handle_t h;
    if (s_nvs_ok && nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, key, &v) != ESP_OK) {
            v = def;
        }
        nvs_close(h);
    }
    return v;
}

void app_state_set_u32(const char *key, uint32_t value)
{
    nvs_handle_t h;
    if (s_nvs_ok && nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_u32(h, key, value) == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
    }
}
