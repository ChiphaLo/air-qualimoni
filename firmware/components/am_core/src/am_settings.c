#include "am_settings.h"

#include <string.h>

void am_settings_defaults(am_settings_t *s)
{
    memset(s, 0, sizeof(*s));
    s->upload_en = true;
    s->brightness = 70;
    s->screen_off_s = 300;
    s->tz_min = 8 * 60;
}

void am_settings_sanitize(am_settings_t *s)
{
    s->wifi_ssid[sizeof(s->wifi_ssid) - 1] = '\0';
    s->wifi_pass[sizeof(s->wifi_pass) - 1] = '\0';
    s->server_url[sizeof(s->server_url) - 1] = '\0';
    s->token[sizeof(s->token) - 1] = '\0';
    if (s->brightness < 10) {
        s->brightness = 10;
    }
    if (s->brightness > 100) {
        s->brightness = 100;
    }
    if (s->temp_offset_centi < -1000) {
        s->temp_offset_centi = -1000;
    }
    if (s->temp_offset_centi > 1000) {
        s->temp_offset_centi = 1000;
    }
    if (s->altitude_m > 5000) {
        s->altitude_m = 5000;
    }
    if (s->theme > 2) {
        s->theme = 0;
    }
    if (s->tz_min < -12 * 60 || s->tz_min > 14 * 60) {
        s->tz_min = 8 * 60;
    }
}
