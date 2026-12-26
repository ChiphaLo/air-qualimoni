/* 局域网升级：只在用户从屏幕上打开时才运行的一个小网页（端口 80）。
 *   GET  /        上传页（ota_page.html）
 *   GET  /info    {"id":"am-xxxxxx","version":"0.2.0"}
 *   POST /code    只核对验证码，免得传完几 MB 才发现输错
 *   POST /update  请求体就是固件文件
 * 后两个要在请求头 X-Code 里带上屏幕上的六位验证码。自定义请求头也挡住了别的网页跨站提交。 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "app_ota.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LAN_TIMEOUT_MS (10 * 60 * 1000) /* 这么久没人用就自动关闭 */
#define MAX_WRONG 10                    /* 验证码错这么多次就锁住，直到在屏幕上重新打开 */
#define RECV_BUF 8192
#define RECV_IDLE_MAX 4 /* 连续这么多次接收超时（每次 5 s）算断开 */

extern const char page_start[] asm("_binary_ota_page_html_start");
extern const char page_end[] asm("_binary_ota_page_html_end");

static const char *TAG = "ota_lan";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_want;    /* 用户要不要开着；受 s_mux 保护 */
static bool s_running; /* lan_task 在运行；受 s_mux 保护 */

static char s_code[8];
static _Atomic int64_t s_last_use_ms;
static int s_wrong; /* 只在 httpd 任务里访问（开启前清零） */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static esp_err_t reply(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, text);
}

/* 验证码对返回 NULL，否则返回要给用户看的原因 */
static const char *check_code(httpd_req_t *req)
{
    if (s_wrong >= MAX_WRONG) {
        return "错误次数过多，请在屏幕上关闭后重新打开";
    }
    char got[sizeof(s_code)] = "";
    if (httpd_req_get_hdr_value_str(req, "X-Code", got, sizeof(got)) != ESP_OK || strcmp(got, s_code) != 0) {
        s_wrong++;
        return "验证码不对";
    }
    atomic_store(&s_last_use_ms, now_ms());
    return NULL;
}

static esp_err_t page_get(httpd_req_t *req)
{
    atomic_store(&s_last_use_ms, now_ms());
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, page_start, page_end - page_start);
}

static esp_err_t info_get(httpd_req_t *req)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"id\":\"%s\",\"version\":\"%s\"}", app_device_id(), app_fw_version());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t code_post(httpd_req_t *req)
{
    const char *why = check_code(req);
    return why ? reply(req, "403 Forbidden", why) : reply(req, "200 OK", "");
}

/* 接收请求体。write 为 false 时只收不写：出错后把剩下的收完，浏览器才能看到回应而不是"连接被重置"。
 * 连接断了返回 false；写入出错时把原因放进 *why，剩余字节数留在 *left */
static bool receive(httpd_req_t *req, char *buf, size_t *left, bool write, const char **why)
{
    int idle = 0;
    while (*left > 0) {
        const int n = httpd_req_recv(req, buf, *left < RECV_BUF ? *left : RECV_BUF);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++idle < RECV_IDLE_MAX) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        idle = 0;
        *left -= (size_t)n;
        if (write) {
            *why = app_ota_write(buf, (size_t)n);
            if (*why) {
                return true;
            }
        }
    }
    return true;
}

static esp_err_t update_post(httpd_req_t *req)
{
    size_t left = req->content_len;
    const char *status = "403 Forbidden";
    const char *why = check_code(req);
    char *buf = malloc(RECV_BUF);
    if (!buf) {
        return ESP_FAIL;
    }
    if (!why) {
        status = "409 Conflict";
        why = app_ota_claim(UI_OTA_LAN) ? NULL : "正在升级，请稍候";
    }
    if (!why) {
        status = "400 Bad Request";
        ESP_LOGI(TAG, "收到上传，%u 字节", (unsigned)left);
        why = app_ota_open(left);
        if (!why) {
            if (!receive(req, buf, &left, true, &why)) {
                app_ota_fail("上传中断");
                free(buf);
                return ESP_FAIL;
            }
            if (!why) {
                why = app_ota_finish();
            }
        }
    }
    const char *ignored = NULL;
    const bool alive = receive(req, buf, &left, false, &ignored);
    free(buf);
    atomic_store(&s_last_use_ms, now_ms());
    if (!alive) {
        return ESP_FAIL;
    }
    return why ? reply(req, status, why) : reply(req, "200 OK", "");
}

static httpd_handle_t server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.task_priority = 2; /* 低于界面 */
    cfg.core_id = 1;
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;
    httpd_handle_t h = NULL;
    esp_err_t err = httpd_start(&h, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err));
        return NULL;
    }
    static const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = page_get},
        {.uri = "/info", .method = HTTP_GET, .handler = info_get},
        {.uri = "/code", .method = HTTP_POST, .handler = code_post},
        {.uri = "/update", .method = HTTP_POST, .handler = update_post},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(h, &uris[i]);
    }
    return h;
}

static bool wanted(void)
{
    portENTER_CRITICAL(&s_mux);
    const bool want = s_want;
    portEXIT_CRITICAL(&s_mux);
    return want;
}

/* 网页的开和关都在这个任务里做：httpd_stop 要等正在处理的请求结束，不能放在界面线程或请求处理函数里 */
static void lan_task(void *arg)
{
    (void)arg;
    for (;;) {
        snprintf(s_code, sizeof(s_code), "%06u", (unsigned)(esp_random() % 1000000u));
        s_wrong = 0;
        atomic_store(&s_last_use_ms, now_ms());
        httpd_handle_t h = server_start();
        if (h) {
            app_ota_publish_lan(true, s_code);
            while (app_ota_busy() || (wanted() && now_ms() - atomic_load(&s_last_use_ms) < LAN_TIMEOUT_MS)) {
                vTaskDelay(pdMS_TO_TICKS(200));
            }
            app_ota_publish_lan(false, NULL);
            httpd_stop(h);
        } else if (app_ota_claim(UI_OTA_LAN)) {
            app_ota_fail("无法打开上传页");
        }
        /* 关的过程中用户又点了打开：再来一轮；超时或启动失败则算用户关了 */
        portENTER_CRITICAL(&s_mux);
        const bool again = h && s_want && now_ms() - atomic_load(&s_last_use_ms) < LAN_TIMEOUT_MS;
        if (!again) {
            s_want = false;
            s_running = false;
        }
        portEXIT_CRITICAL(&s_mux);
        if (!again) {
            break;
        }
    }
    vTaskDelete(NULL);
}

void app_ota_lan(bool on)
{
    portENTER_CRITICAL(&s_mux);
    s_want = on;
    const bool start = on && !s_running;
    if (start) {
        s_running = true;
    }
    portEXIT_CRITICAL(&s_mux);
    if (start && xTaskCreatePinnedToCore(lan_task, "ota_lan", 4096, NULL, 2, NULL, 1) != pdPASS) {
        portENTER_CRITICAL(&s_mux);
        s_want = s_running = false;
        portEXIT_CRITICAL(&s_mux);
    }
}
