/* 室内空气监测仪固件入口。
 *
 * 任务划分：
 *   sample（优先级 5）每秒一次：读四颗传感器 → 分钟聚合 → 写存储卡
 *   LVGL  （优先级 4）界面刷新与触摸，由 esp_lvgl_port 创建
 *   net   （优先级 4）Wi-Fi、对时、上传、设置落盘
 * 三者只通过 am_app（带互斥锁）和 app_settings 交换数据。 */
#include <stdio.h>
#include <stdlib.h>

#include "am_clock.h"
#include "am_ui.h"
#include "app.h"
#include "app_net.h"
#include "app_ota.h"
#include "app_settings.h"
#include "board.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ui_backend_esp.h"

#define HIST_CAP (24u * 3600u / AM_REC_PERIOD_S) /* 内存里保留 24 小时的记录（约 190 KB，放 PSRAM） */
#define SD_DATA_DIR APP_SD_MOUNT "/airmon"
#define TIME_SAVE_PERIOD_S 300
#define HEAP_LOG_S 60 /* 定期记一笔内存余量，便于查偶发的分配失败 */

static const char *TAG = "main";

am_app_t g_app;
static SemaphoreHandle_t s_app_lock;
static bool s_display_ok;
static char s_device_id[16] = "am-000000";

const char *app_device_id(void)
{
    return s_device_id;
}

const char *app_fw_version(void)
{
    return esp_app_get_description()->version;
}

static int64_t uptime_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void port_lock(void *ctx)
{
    (void)ctx;
    xSemaphoreTake(s_app_lock, portMAX_DELAY);
}

static void port_unlock(void *ctx)
{
    (void)ctx;
    xSemaphoreGive(s_app_lock);
}

/* 板上没有 RTC 电池：把校准过的时间定期记到闪存里，下次开机在联网前先从这个时刻接着走 */
static void port_save_time(void *ctx, uint32_t epoch)
{
    (void)ctx;
    static uint32_t s_saved;
    if (epoch - s_saved >= TIME_SAVE_PERIOD_S) {
        s_saved = epoch;
        app_state_set_u32(APP_KEY_TIME, epoch);
    }
}

static void sample_task(void *arg)
{
    (void)arg;
    static const char *const names[AM_SENSOR_COUNT] = {
        [AM_SENSOR_SPS30] = "SPS30",
        [AM_SENSOR_SCD41] = "SCD41",
        [AM_SENSOR_SHT40] = "SHT40",
        [AM_SENSOR_SGP41] = "SGP41",
    };
    am_sensor_status_t last_status[AM_SENSOR_COUNT] = {0};
    am_scd_asc_t last_asc = AM_SCD_ASC_UNKNOWN;
    bool last_stable = false;
    uint32_t bus_recover_n = 0;
    uint32_t heap_logged_s = 0;
    bool first = true;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        am_app_tick(&g_app);
        app_ota_tick(s_display_ok);
        am_app_status_t status;
        am_app_get_status(&g_app, &status);
        for (size_t i = 0; i < AM_SENSOR_COUNT; i++) {
            am_sensor_status_t *st = &status.sensor[i];
            if (first || st->state != last_status[i].state || st->last_err != last_status[i].last_err) {
                ESP_LOGI("sensor_status", "%s state=%d last_err=%d streak=%u total=%u", names[i],
                         st->state, st->last_err, (unsigned)st->err_streak, (unsigned)st->err_total);
                last_status[i] = *st;
            }
        }
        /* sensors 归采集线程所有，这里直接读 */
        if (g_app.sensors.bus_recover_n != bus_recover_n) {
            bus_recover_n = g_app.sensors.bus_recover_n;
            ESP_LOGW("sensor_status", "传感器总线不通，第 %u 次重建", (unsigned)bus_recover_n);
        }
        /* 自动校准状态只在变化时打一次 */
        am_scd_asc_t asc = g_app.sensors.scd_asc;
        if (asc != last_asc) {
            if (asc == AM_SCD_ASC_TURNED_OFF) {
                ESP_LOGI("sensor_status", "SCD41 自动校准：已关闭并写入传感器");
            } else if (asc == AM_SCD_ASC_OFF) {
                ESP_LOGI("sensor_status", "SCD41 自动校准：已是关闭");
            }
            last_asc = asc;
        }
        /* 能否校准的稳定判据变化时记一笔，便于对照室外校准时的情况 */
        if (status.co2_stable != last_stable) {
            float dp, dc;
            am_sensors_co2_stable(&g_app.sensors, status.uptime_s, &dp, &dc);
            ESP_LOGI("sensor_status", "CO2 读数%s（末 1 分钟比头 1 分钟 %+.1f ppm，%+.2f °C）",
                     status.co2_stable ? "已稳定，可以校准" : "不稳定", (double)dp, (double)dc);
            last_stable = status.co2_stable;
        }
        if (first || status.uptime_s - heap_logged_s >= HEAP_LOG_S) {
            heap_logged_s = status.uptime_s;
            const uint32_t in = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
            ESP_LOGI("heap", "内部 %u/最大块 %u/历史最低 %u  DMA %u/最大块 %u  PSRAM %u/最大块 %u",
                     (unsigned)heap_caps_get_free_size(in), (unsigned)heap_caps_get_largest_free_block(in),
                     (unsigned)heap_caps_get_minimum_free_size(in), (unsigned)heap_caps_get_free_size(dma),
                     (unsigned)heap_caps_get_largest_free_block(dma),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        }
        first = false;
        vTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
    }
}

void app_main(void)
{
    /* 背光脚有上拉，上电即亮；先接管并关掉，等界面画好再由界面点亮 */
    board_backlight_init();

    app_settings_init();
    am_settings_t cfg;
    app_settings_get(&cfg);

    uint8_t mac[6];
    if (esp_efuse_mac_get_default(mac) == ESP_OK) {
        snprintf(s_device_id, sizeof(s_device_id), "am-%02x%02x%02x", mac[3], mac[4], mac[5]);
    }
    ESP_LOGI(TAG, "%s  固件 %s  硬件 %s", s_device_id, app_fw_version(), BOARD_HW_REV);
    app_ota_init();

    am_clock_init(uptime_ms);
    am_clock_set(app_state_get_u32(APP_KEY_TIME, AM_EPOCH_FALLBACK), false);

    am_record_t *ring = heap_caps_calloc(HIST_CAP, sizeof(am_record_t), MALLOC_CAP_SPIRAM);
    if (!ring) {
        ring = calloc(HIST_CAP, sizeof(am_record_t));
    }
    if (!ring) {
        ESP_LOGE(TAG, "内存不足");
        abort();
    }
    s_app_lock = xSemaphoreCreateMutex();
    const am_app_port_t port = {NULL, port_lock, port_unlock, port_save_time};
    const am_sensors_cfg_t sensors = {
        .temp_offset_c = (float)cfg.temp_offset_centi / 100.f,
        .altitude_m = cfg.altitude_m,
        .sht_addr = 0, /* 自动识别 SHT40 的 0x44、0x45、0x46 地址变体 */
        .sps30_addr = BOARD_I2C_ADDR_SPS30,
        .scd41_addr = BOARD_I2C_ADDR_SCD41,
        .bus_recover = board_sensor_bus_recover,
    };
    am_app_init(&g_app, &port, ring, HIST_CAP, &sensors);
    ui_backend_esp_init(&g_app);

    lv_display_t *disp = NULL;
    if (board_display_init(&disp) == ESP_OK && board_lvgl_lock(0)) {
#if CONFIG_AM_UI_BENCH
        board_copy_bench();
#endif
        am_ui_init(disp);
#if CONFIG_AM_UI_PERF_LOG
        am_ui_perf_log(true); /* 每段过渡一行帧率日志（标签 ui） */
#endif
#if CONFIG_AM_UI_BENCH
        am_ui_bench_start(NULL); /* 动画性能自测，结果写到日志（标签 ui） */
#endif
        board_lvgl_unlock();
        s_display_ok = true;
    } else {
        ESP_LOGE(TAG, "屏幕不可用，仅采集与上传");
    }

    /* 存储卡要在采集开始前接上（先把最近 24 小时读回内存），也要在 Wi-Fi 启动之前：
     * 卡槽和 ESP-Hosted 共用一个 SDMMC 控制器，它的初始化函数不能和另一个卡槽上的传输同时进行。 */
    if (board_sd_mount(APP_SD_MOUNT) == ESP_OK) {
        int restored = am_app_attach_store(&g_app, SD_DATA_DIR);
        if (restored < 0) {
            ESP_LOGE(TAG, "无法使用 %s", SD_DATA_DIR);
        } else {
            ESP_LOGI(TAG, "从存储卡读回 %d 条记录", restored);
        }
    }

    if (board_sensor_bus_init() != ESP_OK) {
        ESP_LOGE(TAG, "传感器总线初始化失败");
    }
    /* 采集放在另一个核上、优先级低于界面：传感器总线出问题时的忙等不会卡住动画 */
    xTaskCreatePinnedToCore(sample_task, "sample", 8 * 1024, NULL, 2, NULL, 1);

    app_net_start(&g_app);
}

