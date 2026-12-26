/* 用户设置。结构体本身可移植；持久化由平台实现（固件用 NVS）。 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char wifi_ssid[33];
    char wifi_pass[65];
    char server_url[128]; /* 完整上传地址，如 https://example.com/api/v1/ingest */
    char token[65];
    bool upload_en;
    uint8_t brightness;        /* 10–100 % */
    uint16_t screen_off_s;     /* 0 = 常亮 */
    int16_t temp_offset_centi; /* 温度校准，0.01 °C，加到 SHT40 读数上 */
    uint16_t altitude_m;       /* SCD41 海拔补偿 */
    int16_t tz_min;            /* 本地时间相对 UTC 的分钟数 */
    uint8_t theme;             /* 界面主题：0 深色，1 浅色，2 自动（本地时间 7:00–19:00 浅色） */
} am_settings_t;

void am_settings_defaults(am_settings_t *s);
/* 把越界的值拉回合法范围，并保证字符串以 \0 结尾 */
void am_settings_sanitize(am_settings_t *s);

#ifdef __cplusplus
}
#endif
