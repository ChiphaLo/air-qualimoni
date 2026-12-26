#include "app_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "am_clock.h"
#include "am_fwimg.h"
#include "am_upload.h"
#include "app.h"
#include "app_ota.h"
#include "app_settings.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define N_CFG (1u << 0)
#define N_SCAN_REQ (1u << 1)
#define N_SCAN_DONE (1u << 2)
#define N_DISCONNECTED (1u << 3)
#define N_GOT_IP (1u << 4)
#define N_TIME (1u << 5)
#define N_OTA_CHECK (1u << 6)
#define N_OTA_INSTALL (1u << 7)
#define N_LINK_EVENTS (N_DISCONNECTED | N_GOT_IP)

#define SCAN_RAW_MAX 40
#define SCAN_OUT_MAX 24
#define SCAN_TIMEOUT_MS 15000
#define CONNECT_TIMEOUT_MS 30000
#define FAILS_BEFORE_REPORT 3 /* 连上过的热点连续失败这么多次后才显示"连接失败"；后台始终继续重试 */
#define RETRY_MAX_S 60
#define RSSI_PERIOD_MS 5000
#define UPLOAD_PERIOD_MS 20000
#define UPLOAD_BATCHES_PER_STEP 4
#define HTTP_TIMEOUT_MS 10000
#define HTTP_STATS_PERIOD_MS (10 * 60 * 1000) /* 每 10 分钟在串口汇总一次上传耗时与新建连接次数 */
#define OTA_FIRST_CHECK_MS (60 * 1000)        /* 联网 1 分钟后查一次新固件，之后每天一次；没查成过 1 小时再试 */
#define OTA_CHECK_PERIOD_MS (24 * 3600 * 1000)
#define OTA_CHECK_RETRY_MS (3600 * 1000)
#define OTA_BUF 4096

static const char *TAG = "net";

typedef enum { LINK_IDLE = 0, LINK_CONNECTING, LINK_CONNECTED, LINK_WAIT } link_t;

/* 界面线程与网络任务共享，受 s_lock 保护 */
static SemaphoreHandle_t s_lock;
static app_net_status_t s_st;
static ui_ap_t s_aps[SCAN_OUT_MAX];
static int s_ap_n;
static bool s_scan_busy;

static TaskHandle_t s_task;

/* 只在网络任务里访问 */
static struct {
    am_app_t *app;
    am_uploader_t up;
    bool wifi_ok;
    char ssid[33], pass[65];
    char url[128], token[65];
    bool upload_en;
    link_t link;
    bool was_connected; /* 当前这组账号密码连上过 */
    int fails;
    int64_t retry_at_ms, connect_started_ms;
    bool scanning;
    int64_t scan_deadline_ms;
    bool sntp_started;
    int64_t ota_check_at_ms; /* 下次自动查新固件的时刻，0 = 还没联过网 */
    uint32_t pending; /* 本轮还没处理的通知位 */
} n;

/* 上传用一条持久的 HTTPS 连接（HTTP/1.1 keep-alive，Caddy 默认空闲 5 分钟才断）：只在第一次和连接断掉后
 * 做 TLS 握手，之后每 20 s 的上传都复用它。握手要做证书链验证和 ECDHE，还要申请一批 DMA 内存；
 * 复用后每次上传只剩加密传输几 KB 数据。只在网络任务里访问。 */
static struct {
    esp_http_client_handle_t c;
    bool fresh; /* 本次请求新建了连接（HTTP_EVENT_ON_CONNECTED） */
    uint32_t posts, handshakes, fails;
    int64_t reuse_us, handshake_us;
    int64_t stats_at_ms;
} h;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void http_drop(void)
{
    if (h.c) {
        esp_http_client_cleanup(h.c);
        h.c = NULL;
    }
}

static void notify(uint32_t bits)
{
    if (s_task) {
        xTaskNotify(s_task, bits, eSetBits);
    }
}

static void publish_wifi(ui_wifi_state_t state)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.wifi = state;
    snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", n.ssid);
    if (state != UI_WIFI_CONNECTED) {
        s_st.rssi = 0;
        s_st.ip[0] = '\0';
    }
    xSemaphoreGive(s_lock);
}

/* ── 事件（在系统事件任务 / TCP-IP 任务里执行，只做记录和通知） ── */
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        /* 本机主动断开（esp_wifi_disconnect）也会产生这个事件，状态已由发起方处理，不再通知。
         * 万一热点也用这个原因码踢人，net_task 里定期查询信号强度时会发现连接没了。 */
        if (((const wifi_event_sta_disconnected_t *)data)->reason != WIFI_REASON_ASSOC_LEAVE) {
            notify(N_DISCONNECTED);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        notify(N_SCAN_DONE);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        snprintf(s_st.ip, sizeof(s_st.ip), IPSTR, IP2STR(&e->ip_info.ip));
        xSemaphoreGive(s_lock);
        notify(N_GOT_IP);
    }
}

static void on_time_sync(struct timeval *tv)
{
    (void)tv;
    notify(N_TIME);
}

/* ── 连接 ── */
/* 刚输入的账号密码第一次失败就告诉用户（多半是密码错了）；用过的热点偶尔连不上先不声张 */
static bool report_failure(void)
{
    return n.fails >= (n.was_connected ? FAILS_BEFORE_REPORT : 1);
}

static void link_failed(void)
{
    n.fails++;
    int wait_s = 1;
    for (int i = 0; i < n.fails && wait_s < RETRY_MAX_S; i++) {
        wait_s *= 2;
    }
    if (wait_s > RETRY_MAX_S) {
        wait_s = RETRY_MAX_S;
    }
    n.link = LINK_WAIT;
    n.retry_at_ms = now_ms() + wait_s * 1000;
    publish_wifi(report_failure() ? UI_WIFI_FAILED : UI_WIFI_CONNECTING);
}

static void sta_connect(void)
{
    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    memcpy(wc.sta.ssid, n.ssid, strnlen(n.ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, n.pass, strnlen(n.pass, sizeof(wc.sta.password)));
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err == ESP_OK) {
        err = esp_wifi_connect();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发起连接失败: %s", esp_err_to_name(err));
        link_failed();
        return;
    }
    n.link = LINK_CONNECTING;
    n.connect_started_ms = now_ms();
    if (!report_failure()) {
        publish_wifi(UI_WIFI_CONNECTING);
    }
}

/* 主动断开，并丢弃断开之前排队的连接事件（它们说的是上一次连接） */
static void sta_drop(void)
{
    http_drop();
    if (n.link == LINK_CONNECTING || n.link == LINK_CONNECTED) {
        esp_wifi_disconnect();
        ulTaskNotifyValueClear(NULL, N_LINK_EVENTS);
        n.pending &= ~N_LINK_EVENTS;
    }
    n.link = LINK_IDLE;
}

/* 当前是否连在设置的那个热点上；顺便更新信号强度 */
static bool sta_check(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || strncmp((const char *)ap.ssid, n.ssid, sizeof(ap.ssid)) != 0) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.rssi = ap.rssi;
    xSemaphoreGive(s_lock);
    return true;
}

static void on_got_ip(void)
{
    /* 换热点的瞬间可能收到旧连接迟到的事件，以实际连着的热点为准 */
    if (n.link == LINK_IDLE || !sta_check()) {
        return;
    }
    n.link = LINK_CONNECTED;
    n.was_connected = true;
    n.fails = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.wifi = UI_WIFI_CONNECTED;
    snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", n.ssid);
    xSemaphoreGive(s_lock);
    if (n.ota_check_at_ms == 0) {
        n.ota_check_at_ms = now_ms() + OTA_FIRST_CHECK_MS;
    }

    if (!n.sntp_started) {
        esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_AM_NTP_SERVER);
        sc.sync_cb = on_time_sync;
        esp_err_t err = esp_netif_sntp_init(&sc);
        if (err == ESP_OK) {
            n.sntp_started = true;
        } else {
            ESP_LOGE(TAG, "SNTP: %s", esp_err_to_name(err));
        }
    }
}

static void on_disconnected(void)
{
    http_drop(); /* 旧连接已经不通了，下次上传直接新建 */
    if (n.link == LINK_CONNECTED) {
        /* 原本连着的：马上重连一次，不算失败 */
        n.fails = 0;
        n.link = LINK_WAIT;
        n.retry_at_ms = now_ms() + 1000;
        publish_wifi(UI_WIFI_CONNECTING);
    } else if (n.link == LINK_CONNECTING) {
        link_failed();
    }
}

/* ── 扫描 ── */
static void scan_publish(const ui_ap_t *aps, int cnt)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (cnt > 0) {
        memcpy(s_aps, aps, sizeof(ui_ap_t) * (size_t)cnt);
    }
    s_ap_n = cnt;
    s_scan_busy = false;
    xSemaphoreGive(s_lock);
}

static void scan_begin(void)
{
    if (n.scanning) {
        return;
    }
    if (!n.wifi_ok) {
        scan_publish(NULL, 0);
        return;
    }
    if (n.link == LINK_CONNECTING) {
        /* 正在连接时不能扫描：先停下，扫完再接着连 */
        sta_drop();
        n.link = LINK_WAIT;
        n.retry_at_ms = now_ms();
    }
    esp_err_t err = esp_wifi_scan_start(NULL, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "扫描失败: %s", esp_err_to_name(err));
        scan_publish(NULL, 0);
        return;
    }
    n.scanning = true;
    n.scan_deadline_ms = now_ms() + SCAN_TIMEOUT_MS;
}

static void scan_end(void)
{
    n.scanning = false;

    ui_ap_t out[SCAN_OUT_MAX];
    int cnt = 0;
    uint16_t num = SCAN_RAW_MAX;
    wifi_ap_record_t *recs = calloc(num, sizeof(*recs));
    if (recs && esp_wifi_scan_get_ap_records(&num, recs) == ESP_OK) {
        for (int i = 0; i < num; i++) {
            const char *ssid = (const char *)recs[i].ssid;
            if (!ssid[0]) {
                continue; /* 隐藏的热点 */
            }
            int k = 0;
            while (k < cnt && strncmp(out[k].ssid, ssid, sizeof(out[k].ssid)) != 0) {
                k++;
            }
            if (k == cnt) {
                if (cnt == SCAN_OUT_MAX) {
                    continue;
                }
                memset(&out[cnt], 0, sizeof(out[cnt]));
                snprintf(out[cnt].ssid, sizeof(out[cnt].ssid), "%.32s", ssid);
                out[cnt].rssi = recs[i].rssi;
                out[cnt].secure = recs[i].authmode != WIFI_AUTH_OPEN;
                cnt++;
            } else if (recs[i].rssi > out[k].rssi) {
                /* 同名的多个热点（Mesh、双频合一）只留信号最强的 */
                out[k].rssi = recs[i].rssi;
                out[k].secure = recs[i].authmode != WIFI_AUTH_OPEN;
            }
        }
        for (int i = 1; i < cnt; i++) {
            ui_ap_t t = out[i];
            int j = i;
            while (j > 0 && out[j - 1].rssi < t.rssi) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = t;
        }
    } else {
        esp_wifi_clear_ap_list();
    }
    free(recs);
    scan_publish(out, cnt);
}

/* ── 上传 ── */
static bool url_ok(const char *url)
{
    return strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0;
}

static int up_fetch(void *ctx, uint32_t after_ts, am_record_t *out, int max)
{
    (void)ctx;
    return am_app_fetch_after(n.app, after_ts, out, max);
}

static esp_err_t http_event(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_CONNECTED) {
        h.fresh = true;
    }
    return ESP_OK;
}

static void set_auth(esp_http_client_handle_t c)
{
    if (n.token[0]) {
        char auth[sizeof(n.token) + 8];
        snprintf(auth, sizeof(auth), "Bearer %s", n.token);
        esp_http_client_set_header(c, "Authorization", auth);
    }
}

static esp_http_client_handle_t http_client(void)
{
    if (h.c) {
        return h.c;
    }
    const esp_http_client_config_t cfg = {
        .url = n.url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = http_event,
    };
    h.c = esp_http_client_init(&cfg);
    if (!h.c) {
        return NULL;
    }
    esp_http_client_set_header(h.c, "Content-Type", "application/json");
    set_auth(h.c);
    return h.c;
}

static esp_err_t http_post_once(const char *body, size_t len)
{
    esp_http_client_handle_t c = http_client();
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    h.fresh = false;
    esp_http_client_set_post_field(c, body, (int)len);
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = esp_http_client_perform(c);
    const int64_t dt = esp_timer_get_time() - t0;
    if (err == ESP_OK) {
        h.posts++;
        if (h.fresh) {
            h.handshakes++;
            h.handshake_us += dt;
            ESP_LOGI(TAG, "新建 HTTPS 连接，含握手 %lld ms", dt / 1000);
        } else {
            h.reuse_us += dt;
        }
    }
    return err;
}

static int up_post(void *ctx, const char *body, size_t len)
{
    (void)ctx;
    esp_err_t err = http_post_once(body, len);
    if (err != ESP_OK && !h.fresh) {
        /* 复用的连接可能已被服务器或中间的路由器悄悄关掉：换一条新连接马上再试一次 */
        http_drop();
        err = http_post_once(body, len);
    }
    int status = -1;
    if (err == ESP_OK) {
        status = esp_http_client_get_status_code(h.c);
        if (status < 200 || status >= 300) {
            ESP_LOGW(TAG, "上传被拒绝: HTTP %d", status);
        }
    } else {
        h.fails++;
        ESP_LOGW(TAG, "上传失败: %s", esp_err_to_name(err));
        http_drop();
    }

    const int64_t now = now_ms();
    if (h.stats_at_ms == 0) {
        h.stats_at_ms = now;
    } else if (now - h.stats_at_ms >= HTTP_STATS_PERIOD_MS) {
        const uint32_t reused = h.posts - h.handshakes;
        ESP_LOGI(TAG, "近 10 分钟上传 %u 次：新建连接 %u 次（平均 %lld ms），复用 %u 次（平均 %lld ms），失败 %u 次",
                 (unsigned)h.posts, (unsigned)h.handshakes, h.handshakes ? h.handshake_us / h.handshakes / 1000 : 0,
                 (unsigned)reused, reused ? h.reuse_us / reused / 1000 : 0, (unsigned)h.fails);
        h.posts = h.handshakes = h.fails = 0;
        h.reuse_us = h.handshake_us = 0;
        h.stats_at_ms = now;
    }
    return status;
}

static void up_save_cursor(void *ctx, uint32_t cursor_ts)
{
    (void)ctx;
    app_state_set_u32(APP_KEY_CURSOR, cursor_ts);
}

static void upload_step(void)
{
    /* 没对过时的记录时间戳只是估计值，不上传；对时后它们会被修正 */
    if (n.link != LINK_CONNECTED || !n.upload_en || !url_ok(n.url) || !am_clock_synced()) {
        return;
    }
    if (am_app_latest_ts(n.app) <= n.up.cursor_ts) {
        return;
    }
    am_uploader_step(&n.up, am_clock_now(), UPLOAD_BATCHES_PER_STEP);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.upload_last_status = n.up.last_status;
    s_st.upload_last_ok = n.up.last_ok_time;
    s_st.upload_sent = n.up.sent_total;
    xSemaphoreGive(s_lock);
}

/* ── 在线升级：GitHub Releases ──
 * 不用 api.github.com：它对未登录的请求按出口 IP 限次，同一出口的人多了就查不到。改用两个固定网址：
 *   .../releases/latest                        跳转到 .../releases/tag/v0.3.0，从跳转目标里读版本号
 *   .../releases/latest/download/firmware.bin  跳转两次后是镜像本身（最后一跳的地址带签名，近 1 KB 长） */
#define FW_RELEASES "https://github.com/" CONFIG_AM_UPDATE_REPO "/releases/latest"
#define FW_ASSET FW_RELEASES "/download/firmware.bin"
#define FW_MAX_HOPS 5

static bool is_redirect(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

/* GET url 并跟随跳转。跳转目标里出现 stop 时停在那里、不再请求它（stop 可为 NULL）。
 * 成功返回 NULL，*out 是停下来的连接（由调用方释放，地址用 esp_http_client_get_url 取）；否则返回原因 */
static const char *web_get(const char *url, const char *stop, esp_http_client_handle_t *out)
{
    *out = NULL;
    if (n.link != LINK_CONNECTED) {
        return "未联网";
    }
    http_drop(); /* 同一时刻只留一条 TLS 连接，省内存；下次上传会重建 */
    const esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = OTA_BUF,
        .buffer_size_tx = OTA_BUF, /* 请求行要放得下带签名的长地址 */
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return "内存不足";
    }
    const char *why = "连不上 GitHub";
    for (int hop = 0; hop < FW_MAX_HOPS; hop++) {
        if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0) {
            break;
        }
        const int status = esp_http_client_get_status_code(c);
        if (!is_redirect(status)) {
            why = status == 200 ? NULL : status == 404 ? "GitHub 上找不到固件" : "GitHub 出错";
            break;
        }
        if (esp_http_client_set_redirection(c) != ESP_OK) {
            break;
        }
        esp_http_client_close(c); /* 跳转响应的正文不要了，下一跳新建连接 */
        char at[160];
        if (stop && esp_http_client_get_url(c, at, sizeof(at)) == ESP_OK && strstr(at, stop)) {
            why = NULL;
            break;
        }
    }
    if (why) {
        esp_http_client_cleanup(c);
        return why;
    }
    *out = c;
    return NULL;
}

static void ota_check(void)
{
    esp_http_client_handle_t c;
    app_ota_publish_pkg(UI_OTA_ONLINE, UI_OTA_PKG_CHECKING, NULL, NULL);
    const char *why = web_get(FW_RELEASES, "/releases/tag/", &c);
    if (!why) {
        char url[160], ver[32];
        if (esp_http_client_get_url(c, url, sizeof(url)) == ESP_OK && am_fw_tag_version(url, ver, sizeof(ver))) {
            ESP_LOGI(TAG, "GitHub 上的固件是 %s", ver);
            app_ota_publish_pkg(UI_OTA_ONLINE, UI_OTA_PKG_READY, ver, NULL);
        } else {
            /* 还没有发布过时会跳到发布列表页 */
            app_ota_publish_pkg(UI_OTA_ONLINE, UI_OTA_PKG_NONE, NULL, NULL);
        }
        esp_http_client_cleanup(c);
    } else {
        ESP_LOGW(TAG, "查新固件: %s", why);
        app_ota_publish_pkg(UI_OTA_ONLINE, UI_OTA_PKG_ERROR, NULL, why);
    }
    if (n.ota_check_at_ms) {
        n.ota_check_at_ms = now_ms() + (why ? OTA_CHECK_RETRY_MS : OTA_CHECK_PERIOD_MS);
    }
}

/* 下载期间网络任务不做别的事：上传的记录留在内存里，之后（或重启后从存储卡读回来）补传 */
static void ota_install(void)
{
    esp_http_client_handle_t c;
    const char *why = web_get(FW_ASSET, NULL, &c);
    char *buf = why ? NULL : malloc(OTA_BUF);
    if (!why && !buf) {
        why = "内存不足";
    }
    if (why) {
        app_ota_fail(why);
    } else {
        const int64_t len = esp_http_client_get_content_length(c);
        int64_t got = 0;
        why = app_ota_open(len > 0 ? (size_t)len : 0);
        while (!why && got < len) {
            const int r = esp_http_client_read(c, buf, OTA_BUF);
            if (r > 0) {
                got += r;
                why = app_ota_write(buf, (size_t)r);
            } else {
                why = app_ota_fail("下载中断");
            }
        }
        if (!why) {
            app_ota_finish();
        }
    }
    free(buf);
    if (c) {
        esp_http_client_cleanup(c);
    }
}

/* ── 设置 ── */
static void apply_settings(bool boot)
{
    am_settings_t c;
    app_settings_get(&c);

    if (strcmp(c.server_url, n.url) != 0 || strcmp(c.token, n.token) != 0 || c.upload_en != n.upload_en) {
        snprintf(n.url, sizeof(n.url), "%s", c.server_url);
        snprintf(n.token, sizeof(n.token), "%s", c.token);
        n.upload_en = c.upload_en;
        http_drop(); /* 地址或令牌变了，连接要按新的重建 */
        /* 改了服务器就立刻重试，不等上一次失败的退避时间 */
        n.up.retry_at = 0;
        n.up.fail_streak = 0;
    }

    if (!n.wifi_ok) {
        return;
    }
    if (boot || strcmp(c.wifi_ssid, n.ssid) != 0 || strcmp(c.wifi_pass, n.pass) != 0) {
        sta_drop();
        snprintf(n.ssid, sizeof(n.ssid), "%s", c.wifi_ssid);
        snprintf(n.pass, sizeof(n.pass), "%s", c.wifi_pass);
        n.fails = 0;
        n.was_connected = false;
        if (!n.ssid[0]) {
            publish_wifi(UI_WIFI_IDLE);
        } else if (n.scanning) {
            n.link = LINK_WAIT;
            n.retry_at_ms = now_ms();
            publish_wifi(UI_WIFI_CONNECTING);
        } else {
            sta_connect();
        }
    }
}

static esp_err_t wifi_bring_up(void)
{
    esp_err_t err = esp_netif_init();
    if (err == ESP_OK) {
        err = esp_event_loop_create_default();
    }
    if (err != ESP_OK) {
        return err;
    }
    if (!esp_netif_create_default_wifi_sta()) {
        return ESP_FAIL;
    }
    /* esp_wifi_* 在 ESP32-P4 上由 esp_wifi_remote 转成对 C5 的远程调用（ESP-Hosted，SDIO） */
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init);
    if (err != ESP_OK) {
        return err;
    }
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL);
    /* 账号密码由本固件自己存（app_settings），不让 Wi-Fi 库再存一份 */
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    return err;
}

static void net_task(void *arg)
{
    (void)arg;
    static const am_upload_io_t io = {NULL, up_fetch, up_post, up_save_cursor};
    am_uploader_init(&n.up, &io, app_device_id(), app_fw_version(), app_state_get_u32(APP_KEY_CURSOR, 0));

    esp_err_t err = wifi_bring_up();
    n.wifi_ok = err == ESP_OK;
    if (!n.wifi_ok) {
        ESP_LOGE(TAG, "Wi-Fi 不可用（%s），设备离线运行", esp_err_to_name(err));
    }
    app_settings_flush(); /* 任务启动前界面上改过的设置 */
    apply_settings(true);

    int64_t next_rssi_ms = 0, next_upload_ms = 0;
    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(1000));
        n.pending = bits;

        if (n.pending & N_CFG) {
            app_settings_flush();
            apply_settings(false);
        }
        if (n.pending & N_SCAN_REQ) {
            scan_begin();
        }
        if (n.pending & N_GOT_IP) {
            on_got_ip();
        }
        if (n.pending & N_DISCONNECTED) {
            on_disconnected();
        }
        if ((n.pending & N_SCAN_DONE) && n.scanning) {
            scan_end();
        }
        if (n.pending & N_TIME) {
            time_t t = time(NULL);
            if (t > (time_t)AM_EPOCH_FALLBACK) {
                am_app_time_synced(n.app, (uint32_t)t);
            }
        }
        if (n.pending & N_OTA_INSTALL) {
            ota_install();
        }

        int64_t now = now_ms();
        if (n.scanning && now >= n.scan_deadline_ms) {
            esp_wifi_scan_stop();
            scan_end();
        }
        if (n.link == LINK_CONNECTING && now - n.connect_started_ms >= CONNECT_TIMEOUT_MS) {
            /* 正常情况下连接失败会有事件通知；这里兜底，防止事件丢失后一直停在"连接中" */
            sta_drop();
            link_failed();
        }
        if (n.link == LINK_WAIT && !n.scanning && now >= n.retry_at_ms) {
            sta_connect();
        }
        if (n.link == LINK_CONNECTED && now >= next_rssi_ms) {
            next_rssi_ms = now + RSSI_PERIOD_MS;
            if (!sta_check()) {
                on_disconnected(); /* 断开事件没收到 */
            }
        }
        if (now >= next_upload_ms) {
            next_upload_ms = now + UPLOAD_PERIOD_MS;
            upload_step();
        }
        if ((n.pending & N_OTA_CHECK) ||
            (n.link == LINK_CONNECTED && n.ota_check_at_ms && now >= n.ota_check_at_ms)) {
            ota_check();
        }
    }
}

void app_net_start(am_app_t *app)
{
    n.app = app;
    s_lock = xSemaphoreCreateMutex();
    /* HTTPS 握手在这个任务的栈上进行 */
    xTaskCreate(net_task, "net", 12 * 1024, NULL, 4, &s_task);
}

void app_net_get_status(app_net_status_t *out)
{
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

void app_net_settings_changed(void)
{
    notify(N_CFG);
}

void app_net_scan_start(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_scan_busy = true;
    xSemaphoreGive(s_lock);
    notify(N_SCAN_REQ);
}

void app_net_ota_check(void)
{
    notify(N_OTA_CHECK);
}

void app_net_ota_install(void)
{
    if (!s_task) {
        app_ota_fail("未联网");
        return;
    }
    notify(N_OTA_INSTALL);
}

int app_net_scan_result(ui_ap_t *out, int max)
{
    if (!s_lock) {
        return 0;
    }
    int cnt = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_scan_busy) {
        cnt = s_ap_n < max ? s_ap_n : max;
        memcpy(out, s_aps, sizeof(ui_ap_t) * (size_t)cnt);
    }
    xSemaphoreGive(s_lock);
    return cnt;
}
