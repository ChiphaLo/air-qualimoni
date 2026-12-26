/* 主流程：采集 → 分钟聚合 → 落盘，以及给界面和上传用的线程安全读接口。
 * 纯 C，平台只需提供一把互斥锁；固件、PC 模拟器、主机测试跑的是同一份代码。
 *
 * 线程约定：am_app_tick() 只在采集线程里调用（I2C 与写卡都发生在这里），其余函数可在任意线程调用。 */
#pragma once

#include "am_history.h"
#include "am_sensors.h"
#include "am_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    /* 时间已校准时每分钟调用一次，平台把它存起来供下次开机估计时间；可为 NULL */
    void (*save_time)(void *ctx, uint32_t epoch);
} am_app_port_t;

typedef struct {
    am_values_t values;
    am_sensor_status_t sensor[AM_SENSOR_COUNT];
    bool bus_fault; /* 传感器总线整条不通 */
    bool fan_cleaning;
    am_frc_t co2_frc;   /* 最近一次 CO₂ 强制校准 */
    uint32_t co2_run_s; /* SCD41 已连续测量的秒数 */
    bool co2_stable;    /* CO₂ 读数已稳定，可以校准 */
    uint32_t uptime_s;
    uint32_t epoch;
    bool time_synced;
    uint32_t hist_count;
    bool store_ok;
    uint32_t store_written;
    uint32_t store_errors;
} am_app_status_t;

typedef struct {
    am_app_port_t port;
    am_sensors_t sensors; /* 只在采集线程访问 */
    am_history_t hist;
    am_store_t store;
    bool store_ok;
    uint32_t store_written, store_errors;
    uint32_t unsaved; /* 带 AM_REC_UNSAVED 标记的记录数 */
    am_values_t values;
    am_sensor_status_t sensor_st[AM_SENSOR_COUNT];
    bool bus_fault;
    bool fan_cleaning;
    bool req_fan_clean, req_cal;
    bool req_frc;
    uint16_t req_frc_ppm;
    am_frc_t frc;
    uint32_t co2_run_s;
    bool co2_stable;
    float req_temp_offset_c;
    uint16_t req_altitude_m;
    uint32_t saved_minute;
} am_app_t;

void am_app_init(am_app_t *a, const am_app_port_t *port, am_record_t *hist_buf, uint32_t hist_cap,
                 const am_sensors_cfg_t *cfg);

/* 存储卡挂载成功后调用一次：把最近 24 小时的记录读回内存。返回读回的条数，目录不可用返回 -1。 */
int am_app_attach_store(am_app_t *a, const char *root);

/* 采集线程每秒调用一次 */
void am_app_tick(am_app_t *a);

/* 网络对时成功后调用。首次对时会把开机以来按估计时间记下的记录修正过来并补写到存储卡。 */
void am_app_time_synced(am_app_t *a, uint32_t epoch);

void am_app_get_status(am_app_t *a, am_app_status_t *out);

/* 取最近 span_s 秒的曲线，均分为 n 段；没有数据的段为 NaN。返回有数据的段数。 */
int am_app_series(am_app_t *a, am_metric_t m, uint32_t span_s, float *out, int n);
/* 与 am_app_series 同一时间段（n 相同）的逐条统计 */
void am_app_stats(am_app_t *a, am_metric_t m, uint32_t span_s, int n, am_stats_t *out);

/* 上传用：取 ts > after_ts 的记录。有存储卡时从卡里读（含断网期间的积压），否则从内存读。 */
int am_app_fetch_after(am_app_t *a, uint32_t after_ts, am_record_t *out, int max);
uint32_t am_app_latest_ts(am_app_t *a);

void am_app_request_fan_clean(am_app_t *a);
/* 把当前空气当作 target_ppm 做一次 CO₂ 强制校准；结果看 am_app_status_t.co2_frc */
void am_app_request_co2_calibration(am_app_t *a, uint16_t target_ppm);
void am_app_set_calibration(am_app_t *a, float temp_offset_c, uint16_t altitude_m);

#ifdef __cplusplus
}
#endif
