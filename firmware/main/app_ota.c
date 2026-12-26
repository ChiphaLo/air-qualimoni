#include "app_ota.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "am_fwimg.h"
#include "app.h"
#include "board.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define SD_FW_PATH APP_SD_MOUNT "/firmware.bin"
#define SD_BUF 8192
#define CONFIRM_AFTER_S 60
#define REBOOT_DELAY_MS 2000 /* 留给界面显示结果、给浏览器回应的时间 */

static const char *TAG = "ota";

static SemaphoreHandle_t s_lock;
static ui_ota_t s_st; /* 受 s_lock 保护 */
static int64_t s_done_ms;
static bool s_unconfirmed; /* 正在运行的是刚升级完、还没确认的固件 */
static bool s_sd_probing;  /* 受 s_lock 保护 */

/* 正在写的镜像。只由占用者（claim 成功的那个任务）访问 */
static struct {
    const esp_partition_t *part;
    esp_ota_handle_t h;
    bool opened;
    size_t size, got;
    uint8_t head[AM_FWIMG_HEAD]; /* 先攒够开头，确认是本设备的固件再动闪存 */
} w;

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

void app_ota_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK) {
        s_unconfirmed = state == ESP_OTA_IMG_PENDING_VERIFY;
    }
    if (s_unconfirmed) {
        ESP_LOGW(TAG, "新固件第一次启动，运行满 %d 秒后确认", CONFIRM_AFTER_S);
        return;
    }
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t desc;
    if (bad && esp_ota_get_partition_description(bad, &desc) == ESP_OK) {
        snprintf(s_st.rolled_back, sizeof(s_st.rolled_back), "%s", desc.version);
        ESP_LOGW(TAG, "上次升级的 %s 没能正常启动，已退回", desc.version);
    }
}

bool app_ota_confirm(void)
{
    if (!s_unconfirmed) {
        return true;
    }
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "确认新固件失败: %s", esp_err_to_name(err));
        return false;
    }
    s_unconfirmed = false;
    ESP_LOGI(TAG, "新固件 %s 已确认", app_fw_version());
    return true;
}

void app_ota_tick(bool display_ok)
{
    const int64_t now = esp_timer_get_time() / 1000;
    if (s_unconfirmed && now >= CONFIRM_AFTER_S * 1000) {
        bool ok = display_ok && board_lvgl_lock(3000);
        if (ok) {
            board_lvgl_unlock();
        }
        if (!ok || !app_ota_confirm()) {
            ESP_LOGE(TAG, "新固件自检没通过，重启后退回原来的固件");
            esp_restart(); /* 没确认就复位，引导程序会换回原来的分区 */
        }
    }
    lock();
    const bool reboot = s_st.state == UI_OTA_DONE && now - s_done_ms >= REBOOT_DELAY_MS;
    unlock();
    if (reboot) {
        ui_backend_restart();
    }
}

void app_ota_get(ui_ota_t *out)
{
    lock();
    *out = s_st;
    unlock();
}

bool app_ota_busy(void)
{
    lock();
    const bool busy = s_st.state != UI_OTA_IDLE;
    unlock();
    return busy;
}

void app_ota_publish_pkg(ui_ota_src_t src, ui_ota_pkg_state_t state, const char *ver, const char *err)
{
    lock();
    ui_ota_pkg_t *p = src == UI_OTA_SD ? &s_st.sd : &s_st.online;
    p->state = state;
    snprintf(p->ver, sizeof(p->ver), "%s", ver ? ver : "");
    snprintf(p->err, sizeof(p->err), "%s", err ? err : "");
    p->newer = state == UI_OTA_PKG_READY && am_version_cmp(p->ver, app_fw_version()) > 0;
    unlock();
}

void app_ota_publish_lan(bool on, const char *code)
{
    lock();
    s_st.lan_on = on;
    snprintf(s_st.lan_code, sizeof(s_st.lan_code), "%s", code ? code : "");
    unlock();
}

/* ── 写入 ── */
bool app_ota_claim(ui_ota_src_t src)
{
    lock();
    const bool ok = s_st.state == UI_OTA_IDLE;
    if (ok) {
        s_st.state = UI_OTA_WRITING;
        s_st.src = src;
        s_st.percent = 0;
    }
    unlock();
    if (ok) {
        memset(&w, 0, sizeof(w));
    }
    return ok;
}

const char *app_ota_fail(const char *why)
{
    if (w.opened) {
        esp_ota_abort(w.h);
        w.opened = false;
    }
    ESP_LOGE(TAG, "升级失败：%s（已收到 %u / %u 字节）", why, (unsigned)w.got, (unsigned)w.size);
    lock();
    snprintf(s_st.err, sizeof(s_st.err), "%s", why);
    s_st.fail_seq++;
    s_st.state = UI_OTA_IDLE;
    unlock();
    return why;
}

const char *app_ota_open(size_t size)
{
    w.size = size;
    w.part = esp_ota_get_next_update_partition(NULL);
    if (s_unconfirmed) {
        return app_ota_fail("刚升级完，请 1 分钟后再试");
    }
    if (!w.part) {
        return app_ota_fail("没有可写的升级分区");
    }
    if (size < AM_FWIMG_HEAD) {
        return app_ota_fail(am_fwimg_err_text(AM_FWIMG_NOT_APP));
    }
    if (size > w.part->size) {
        return app_ota_fail("文件太大");
    }
    return NULL;
}

static const char *flash_write(const void *data, size_t len)
{
    esp_err_t err = esp_ota_write(w.h, data, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
        return app_ota_fail("写入闪存失败");
    }
    return NULL;
}

const char *app_ota_write(const void *data, size_t len)
{
    const uint8_t *p = data;
    if (len > w.size - w.got) {
        return app_ota_fail("文件大小不符");
    }
    if (w.got < sizeof(w.head)) {
        size_t k = sizeof(w.head) - w.got;
        k = k < len ? k : len;
        memcpy(w.head + w.got, p, k);
        w.got += k;
        p += k;
        len -= k;
        if (w.got < sizeof(w.head)) {
            return NULL;
        }
        char ver[32];
        am_fwimg_err_t e = am_fwimg_check(w.head, CONFIG_IDF_FIRMWARE_CHIP_ID, esp_app_get_description()->project_name, ver);
        if (e != AM_FWIMG_OK) {
            return app_ota_fail(am_fwimg_err_text(e));
        }
        ESP_LOGI(TAG, "开始写入 %s（%u 字节）到 %s", ver, (unsigned)w.size, w.part->label);
        /* 边写边擦，不会一开始就长时间占着闪存 */
        esp_err_t err = esp_ota_begin(w.part, OTA_WITH_SEQUENTIAL_WRITES, &w.h);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
            return app_ota_fail("无法写入升级分区");
        }
        w.opened = true;
        lock();
        s_st.rolled_back[0] = '\0'; /* 那个分区的内容已经被覆盖 */
        unlock();
        const char *why = flash_write(w.head, sizeof(w.head));
        if (why) {
            return why;
        }
    }
    if (len) {
        const char *why = flash_write(p, len);
        if (why) {
            return why;
        }
        w.got += len;
    }
    lock();
    s_st.percent = (uint8_t)((uint64_t)w.got * 100u / w.size);
    unlock();
    return NULL;
}

const char *app_ota_finish(void)
{
    if (!w.opened || w.got != w.size) {
        return app_ota_fail("文件不完整");
    }
    w.opened = false; /* esp_ota_end 无论成败都会释放句柄 */
    esp_err_t err = esp_ota_end(w.h); /* 校验整份镜像（各段校验和与末尾的 SHA-256） */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err));
        return app_ota_fail("文件已损坏");
    }
    err = esp_ota_set_boot_partition(w.part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
        return app_ota_fail("无法切换到新固件");
    }
    ESP_LOGW(TAG, "升级完成，即将重启");
    lock();
    s_st.state = UI_OTA_DONE;
    s_st.percent = 100;
    s_done_ms = esp_timer_get_time() / 1000;
    unlock();
    return NULL;
}

/* ── 存储卡 ── */
static void sd_probe(void)
{
    uint8_t head[AM_FWIMG_HEAD];
    int fd = open(SD_FW_PATH, O_RDONLY);
    if (fd < 0) {
        app_ota_publish_pkg(UI_OTA_SD, UI_OTA_PKG_NONE, NULL, NULL);
        return;
    }
    const ssize_t n = read(fd, head, sizeof(head));
    close(fd);
    char ver[32];
    am_fwimg_err_t e = n == (ssize_t)sizeof(head)
                           ? am_fwimg_check(head, CONFIG_IDF_FIRMWARE_CHIP_ID, esp_app_get_description()->project_name, ver)
                           : AM_FWIMG_NOT_APP;
    if (e == AM_FWIMG_OK) {
        app_ota_publish_pkg(UI_OTA_SD, UI_OTA_PKG_READY, ver, NULL);
    } else {
        app_ota_publish_pkg(UI_OTA_SD, UI_OTA_PKG_ERROR, NULL, am_fwimg_err_text(e));
    }
}

static void sd_probe_task(void *arg)
{
    (void)arg;
    sd_probe();
    lock();
    s_sd_probing = false;
    unlock();
    vTaskDelete(NULL);
}

static void sd_install(int fd, uint8_t *buf)
{
    struct stat sb;
    if (fstat(fd, &sb) != 0) {
        app_ota_fail("读取存储卡失败");
        return;
    }
    if (app_ota_open((size_t)sb.st_size)) {
        return;
    }
    for (;;) {
        const ssize_t n = read(fd, buf, SD_BUF);
        if (n < 0) {
            app_ota_fail("读取存储卡失败");
            return;
        }
        if (n == 0) {
            break;
        }
        if (app_ota_write(buf, (size_t)n)) {
            return;
        }
    }
    app_ota_finish();
}

static void sd_install_task(void *arg)
{
    (void)arg;
    /* 按缓存行对齐、能做 DMA，读卡时就不用逐块中转 */
    uint8_t *buf = heap_caps_aligned_alloc(CONFIG_CACHE_L2_CACHE_LINE_SIZE, SD_BUF, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    int fd = open(SD_FW_PATH, O_RDONLY);
    if (!buf) {
        app_ota_fail("内存不足");
    } else if (fd < 0) {
        app_ota_fail("找不到 firmware.bin");
    } else {
        sd_install(fd, buf);
    }
    if (fd >= 0) {
        close(fd);
    }
    heap_caps_free(buf);
    vTaskDelete(NULL);
}

void app_ota_sd_probe(void)
{
    lock();
    const bool go = !s_sd_probing;
    s_sd_probing = true;
    unlock();
    if (go && xTaskCreatePinnedToCore(sd_probe_task, "sd_fw", 4096, NULL, 2, NULL, 1) != pdPASS) {
        lock();
        s_sd_probing = false;
        unlock();
    }
}

void app_ota_sd_install(void)
{
    if (xTaskCreatePinnedToCore(sd_install_task, "sd_ota", 8192, NULL, 2, NULL, 1) != pdPASS) {
        app_ota_fail("内存不足");
    }
}
