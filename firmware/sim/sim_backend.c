/* 模拟器后端：用假 I2C 总线上的四颗"传感器"驱动真实的采集、聚合、存储和上传代码，
 * 只有 Wi-Fi、HTTP 和背光是假的。界面看到的接口与固件完全相同（ui_backend.h）。 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "am_app.h"
#include "am_clock.h"
#include "am_fwimg.h"
#include "am_upload.h"
#include "fake_bus.h"
#include "sim.h"
#include "ui_backend.h"

#define HIST_CAP (24u * 3600u / AM_REC_PERIOD_S)

#define SIM_FW_VERSION "0.2.0" /* 固定值，截图脚本里的新旧版本都相对它而定 */

static am_app_t s_app;
static am_record_t s_ring[HIST_CAP];
static am_settings_t s_cfg;
static am_uploader_t s_up;
static int s_backlight;
static int s_air;
static uint32_t s_last_tick_s;
static uint32_t s_last_upload_s;

static ui_wifi_state_t s_wifi;
static int64_t s_wifi_deadline_ms;
static bool s_wifi_will_ok;
static int64_t s_scan_deadline_ms = -1;

static ui_ota_t s_ota;
static struct {
    char online[32], sd[32];
    const char *fail;
    int64_t check_done_ms, start_ms;
} s_fw = {.online = "0.2.1", .sd = "0.2.0", .check_done_ms = -1};

static const ui_ap_t s_aps[] = {
    {"Home-5G", -48, true},       {"Home-2.4G", -55, true},     {"客厅小米路由", -63, true},
    {"TP-LINK_8F2A", -70, true},  {"ChinaNet-vK3q", -74, true}, {"Guest", -79, false},
    {"办公室打印机 DIRECT-7C", -84, true},
};
#define N_APS ((int)(sizeof(s_aps) / sizeof(s_aps[0])))

/* ── 环境模型：一天里随作息变化的室内空气 ── */
typedef struct {
    float pm25, co2, t, rh, voc, nox;
} env_t;

static float hash01(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return (float)(x & 0xFFFFFF) / (float)0x1000000;
}

/* 每 10 分钟一个随机节点，中间线性插值 */
static float wander(uint32_t ts, uint32_t seed)
{
    uint32_t k = ts / 600u;
    float f = (float)(ts % 600u) / 600.f;
    float a = hash01(k * 2654435761u + seed), b = hash01((k + 1u) * 2654435761u + seed);
    return (a + (b - a) * f) * 2.f - 1.f;
}

static float bump(float hour, float center, float width)
{
    float d = (hour - center) / width;
    return expf(-d * d);
}

static void env_at(uint32_t ts, env_t *e)
{
    float hour = (float)((ts + 8u * 3600u) % 86400u) / 3600.f; /* 北京时间 */
    float cook = bump(hour, 12.2f, 0.35f) + 1.3f * bump(hour, 18.7f, 0.45f) + 0.5f * bump(hour, 7.4f, 0.25f);
    float home = bump(hour, 21.f, 2.6f) + 0.7f * bump(hour, 3.f, 3.5f) + 0.7f * bump(hour, 27.f, 3.5f);
    e->co2 = 440.f + 620.f * home + 140.f * cook + 35.f * wander(ts, 11);
    e->pm25 = 7.f + 30.f * cook + 3.f * wander(ts, 23);
    e->t = 23.2f + 1.8f * bump(hour, 15.f, 4.f) - 1.2f * bump(hour, 5.f, 3.f) + 0.2f * wander(ts, 37);
    e->rh = 47.f - 5.f * bump(hour, 15.f, 4.f) + 6.f * cook + 1.5f * wander(ts, 41);
    e->voc = 95.f + 130.f * cook + 25.f * home + 12.f * wander(ts, 53);
    e->nox = 1.f + 9.f * cook + 0.4f * (wander(ts, 67) + 1.f);
    if (s_air == 1) {
        e->co2 = 980.f + 20.f * wander(ts, 11);
        e->pm25 = 42.f;
    } else if (s_air == 2) {
        e->co2 = 1680.f + 20.f * wander(ts, 11);
        e->pm25 = 66.f;
    } else if (s_air == 3) {
        e->co2 = 2650.f + 20.f * wander(ts, 11);
        e->pm25 = 168.f;
    } else if (s_air == 4) { /* SPS30 供电接触不良：数值冲出量程 */
        e->pm25 = 2941.6f;
    }
    if (e->pm25 < 1.f) {
        e->pm25 = 1.f;
    }
}

static void env_to_bus(uint32_t ts)
{
    env_t e;
    env_at(ts, &e);
    g_fake.pm25 = e.pm25;
    g_fake.pm1 = e.pm25 * 0.72f;
    g_fake.pm4 = e.pm25 * 1.12f;
    g_fake.pm10 = e.pm25 * 1.25f;
    g_fake.co2_ppm = e.co2;
    g_fake.temp_c = e.t;
    g_fake.rh = e.rh;
    /* 金属氧化物传感器：污染物越多阻值越低，原始读数越小 */
    float sv = 30500.f - (e.voc - 100.f) * 22.f, sn = 16500.f - (e.nox - 1.f) * 120.f;
    g_fake.sraw_voc = (uint16_t)(sv < 20000.f ? 20000.f : sv);
    g_fake.sraw_nox = (uint16_t)(sn < 10000.f ? 10000.f : sn);
}

static void prefill_history(uint32_t now)
{
    uint32_t end = now / AM_REC_PERIOD_S * AM_REC_PERIOD_S;
    for (uint32_t ts = end - (HIST_CAP - 30) * AM_REC_PERIOD_S; ts < end; ts += AM_REC_PERIOD_S) {
        env_t e;
        env_at(ts + AM_REC_PERIOD_S / 2u, &e);
        am_record_t r;
        memset(&r, 0, sizeof(r));
        r.ts = ts;
        r.valid = (uint16_t)(AM_BIT(AM_M_COUNT) - 1);
        r.v[AM_M_PM25] = e.pm25;
        r.v[AM_M_PM1] = e.pm25 * 0.72f;
        r.v[AM_M_PM4] = e.pm25 * 1.12f;
        r.v[AM_M_PM10] = e.pm25 * 1.25f;
        r.v[AM_M_CO2] = e.co2;
        r.v[AM_M_TEMP] = e.t;
        r.v[AM_M_RH] = e.rh;
        r.v[AM_M_VOC] = e.voc;
        r.v[AM_M_NOX] = e.nox;
        am_history_push(&s_app.hist, &r);
    }
}

/* ── 上传：真实的上传器，假的 HTTP ── */
static int up_fetch(void *ctx, uint32_t after_ts, am_record_t *out, int max)
{
    (void)ctx;
    return am_app_fetch_after(&s_app, after_ts, out, max);
}

static int up_post(void *ctx, const char *body, size_t len)
{
    (void)ctx;
    (void)body;
    (void)len;
    return s_wifi == UI_WIFI_CONNECTED ? 200 : -1;
}

static void one_second(void)
{
    uint32_t now = am_clock_now();
    env_to_bus(now);
    am_app_tick(&s_app);
    if (s_cfg.upload_en && s_cfg.server_url[0] && s_wifi == UI_WIFI_CONNECTED && now - s_last_upload_s >= 5u &&
        am_app_latest_ts(&s_app) > s_up.cursor_ts) {
        s_last_upload_s = now;
        am_uploader_step(&s_up, now, 4);
    }
}

void sim_backend_init(const char *data_dir, uint32_t warp_s)
{
    static const am_upload_io_t io = {NULL, up_fetch, up_post, NULL};
    /* 截图模式固定在 2026-11-16 21:30（北京时间），每次输出一致；窗口模式用电脑的当前时间 */
    uint32_t now = sim_start_epoch() - warp_s;

    fake_bus_reset();
    am_settings_defaults(&s_cfg);
    snprintf(s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid), "Home-5G");
    snprintf(s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass), "12345678");
    snprintf(s_cfg.server_url, sizeof(s_cfg.server_url), "http://192.168.1.10:8080/api/v1/ingest");
    s_wifi = UI_WIFI_CONNECTED;

    am_clock_init(sim_uptime_ms);
    am_clock_set(now, true);
    const am_sensors_cfg_t sensors = {.bus_recover = fake_bus_recover};
    am_app_init(&s_app, NULL, s_ring, HIST_CAP, &sensors);
    prefill_history(now);
    if (data_dir && am_app_attach_store(&s_app, data_dir) < 0) {
        printf("sim: 无法使用数据目录 %s\n", data_dir);
    }
    am_uploader_init(&s_up, &io, "am-sim001", SIM_FW_VERSION, am_app_latest_ts(&s_app));

    for (uint32_t i = 0; i < warp_s; i++) {
        one_second();
        sim_time_skip(1000);
    }
    s_last_tick_s = am_clock_uptime_s();
}

static void ota_pkg(ui_ota_pkg_t *p, const char *ver)
{
    p->state = ver[0] ? UI_OTA_PKG_READY : UI_OTA_PKG_NONE;
    snprintf(p->ver, sizeof(p->ver), "%s", ver);
    p->newer = ver[0] && am_version_cmp(ver, SIM_FW_VERSION) > 0;
}

static void ota_poll(void)
{
    const int64_t now = sim_uptime_ms();
    if (s_fw.check_done_ms >= 0 && now >= s_fw.check_done_ms) {
        s_fw.check_done_ms = -1;
        ota_pkg(&s_ota.online, s_fw.online);
        ota_pkg(&s_ota.sd, s_fw.sd);
    }
    const int64_t dt = now - s_fw.start_ms;
    if (s_ota.state == UI_OTA_WRITING) {
        s_ota.percent = (uint8_t)(dt >= 3000 ? 100 : dt / 30);
        if (s_fw.fail && dt >= 1500) {
            snprintf(s_ota.err, sizeof(s_ota.err), "%s", s_fw.fail);
            s_fw.fail = NULL;
            s_ota.fail_seq++;
            s_ota.state = UI_OTA_IDLE;
        } else if (dt >= 3000) {
            s_ota.state = UI_OTA_DONE;
        }
    } else if (s_ota.state == UI_OTA_DONE && dt >= 5000) {
        /* 真机在这里重启；模拟器只记一次，然后当作已经回到界面 */
        ui_backend_restart();
        s_ota.state = UI_OTA_IDLE;
    }
}

void sim_backend_poll(void)
{
    uint32_t up = am_clock_uptime_s();
    if (up != s_last_tick_s) {
        s_last_tick_s = up;
        one_second();
    }
    if (s_wifi == UI_WIFI_CONNECTING && sim_uptime_ms() >= s_wifi_deadline_ms) {
        s_wifi = s_wifi_will_ok ? UI_WIFI_CONNECTED : UI_WIFI_FAILED;
    }
    ota_poll();
}

void sim_backend_set_air(int quality)
{
    s_air = quality;
}

int sim_backend_backlight(void)
{
    return s_backlight;
}

/* ── ui_backend.h ── */
void ui_backend_get_status(ui_status_t *out)
{
    memset(out, 0, sizeof(*out));
    am_app_get_status(&s_app, &out->app);
    out->wifi = s_wifi;
    if (s_wifi == UI_WIFI_CONNECTED) {
        snprintf(out->ssid, sizeof(out->ssid), "%s", s_cfg.wifi_ssid);
        snprintf(out->ip, sizeof(out->ip), "192.168.1.23");
        out->rssi = -52;
        for (int i = 0; i < N_APS; i++) {
            if (strcmp(s_aps[i].ssid, s_cfg.wifi_ssid) == 0) {
                out->rssi = s_aps[i].rssi;
            }
        }
    }
    out->upload_last_status = s_up.last_status;
    out->upload_last_ok = s_up.last_ok_time;
    out->upload_sent = s_up.sent_total;
    out->fw_version = SIM_FW_VERSION;
    out->device_id = "am-sim001";
    out->ota = s_ota;
}

int ui_backend_get_series(am_metric_t m, uint32_t span_s, float *out, int n)
{
    return am_app_series(&s_app, m, span_s, out, n);
}

void ui_backend_get_stats(am_metric_t m, uint32_t span_s, int n, am_stats_t *out)
{
    am_app_stats(&s_app, m, span_s, n, out);
}

void ui_backend_get_settings(am_settings_t *out)
{
    *out = s_cfg;
}

void ui_backend_apply_settings(const am_settings_t *in)
{
    bool wifi_changed = strcmp(in->wifi_ssid, s_cfg.wifi_ssid) != 0 || strcmp(in->wifi_pass, s_cfg.wifi_pass) != 0;
    s_cfg = *in;
    am_app_set_calibration(&s_app, (float)s_cfg.temp_offset_centi / 100.f, s_cfg.altitude_m);
    if (wifi_changed) {
        if (!s_cfg.wifi_ssid[0]) {
            s_wifi = UI_WIFI_IDLE;
            return;
        }
        /* 假装连接 2 秒；加密热点的密码不足 8 位就算失败 */
        bool secure = true;
        for (int i = 0; i < N_APS; i++) {
            if (strcmp(s_aps[i].ssid, s_cfg.wifi_ssid) == 0) {
                secure = s_aps[i].secure;
            }
        }
        s_wifi = UI_WIFI_CONNECTING;
        s_wifi_will_ok = !secure || strlen(s_cfg.wifi_pass) >= 8;
        s_wifi_deadline_ms = sim_uptime_ms() + 2000;
    }
}

void ui_backend_set_backlight(uint8_t percent)
{
    s_backlight = percent;
}

void ui_backend_fan_clean(void)
{
    am_app_request_fan_clean(&s_app);
}

void ui_backend_co2_calibrate(uint16_t target_ppm)
{
    am_app_request_co2_calibration(&s_app, target_ppm);
}

static int s_restarts;

void ui_backend_restart(void)
{
    s_restarts++;
}

int sim_backend_restarts(void)
{
    return s_restarts;
}

void ui_backend_ota_check(void)
{
    s_ota.online.state = s_ota.sd.state = UI_OTA_PKG_CHECKING;
    s_ota.online.newer = false;
    s_fw.check_done_ms = sim_uptime_ms() + 800;
}

static void ota_start(ui_ota_src_t src)
{
    s_ota.state = UI_OTA_WRITING;
    s_ota.src = src;
    s_ota.percent = 0;
    s_fw.start_ms = sim_uptime_ms();
}

void ui_backend_ota_start(ui_ota_src_t src)
{
    if (s_ota.state == UI_OTA_IDLE) {
        ota_start(src);
    }
}

void ui_backend_ota_lan(bool on)
{
    s_ota.lan_on = on;
    snprintf(s_ota.lan_code, sizeof(s_ota.lan_code), "%s", on ? "402916" : "");
}

void sim_backend_ota_set(const char *online_ver, const char *sd_ver, const char *rolled_back)
{
    snprintf(s_fw.online, sizeof(s_fw.online), "%s", online_ver);
    snprintf(s_fw.sd, sizeof(s_fw.sd), "%s", sd_ver);
    snprintf(s_ota.rolled_back, sizeof(s_ota.rolled_back), "%s", rolled_back);
}

void sim_backend_ota_fail_next(const char *why)
{
    s_fw.fail = why;
}

bool sim_backend_ota_lan_upload(void)
{
    if (!s_ota.lan_on || s_ota.state != UI_OTA_IDLE) {
        return false;
    }
    ota_start(UI_OTA_LAN);
    return true;
}

void ui_backend_wifi_scan(void)
{
    s_scan_deadline_ms = sim_uptime_ms() + 1200;
}

int ui_backend_wifi_scan_result(ui_ap_t *out, int max)
{
    if (s_scan_deadline_ms < 0 || sim_uptime_ms() < s_scan_deadline_ms) {
        return -1;
    }
    int n = N_APS < max ? N_APS : max;
    memcpy(out, s_aps, sizeof(ui_ap_t) * (size_t)n);
    return n;
}

/* ── 性能记录 ── */
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

int64_t ui_backend_time_us(void)
{
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
    }
    QueryPerformanceCounter(&c);
    return (int64_t)(c.QuadPart * 1000000 / freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
}

void ui_backend_log(const char *line)
{
    printf("%s\n", line);
}
