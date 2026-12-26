#include "am_app.h"

#include <string.h>

#include "am_clock.h"

#define FLUSH_PER_TICK 8 /* 每秒最多补写这么多条，避免对时后一次写卡太久 */

static void lock(am_app_t *a)
{
    if (a->port.lock) {
        a->port.lock(a->port.ctx);
    }
}

static void unlock(am_app_t *a)
{
    if (a->port.unlock) {
        a->port.unlock(a->port.ctx);
    }
}

void am_app_init(am_app_t *a, const am_app_port_t *port, am_record_t *hist_buf, uint32_t hist_cap,
                 const am_sensors_cfg_t *cfg)
{
    memset(a, 0, sizeof(*a));
    if (port) {
        a->port = *port;
    }
    am_sensors_init(&a->sensors, cfg);
    am_history_init(&a->hist, hist_buf, hist_cap);
}

static bool restore_cb(const am_record_t *r, void *ctx)
{
    am_history_push((am_history_t *)ctx, r);
    return true;
}

int am_app_attach_store(am_app_t *a, const char *root)
{
    if (am_store_init(&a->store, root) != 0) {
        return -1;
    }
    uint32_t now = am_clock_now();
    uint32_t after = now > 86400u ? now - 86400u : 0u;
    lock(a);
    int n = am_store_scan(&a->store, after, now, restore_cb, &a->hist);
    a->store_ok = true;
    unlock(a);
    return n;
}

void am_app_tick(am_app_t *a)
{
    uint32_t up = am_clock_uptime_s();

    lock(a);
    bool fan = a->req_fan_clean;
    bool cal = a->req_cal;
    bool frc = a->req_frc;
    uint16_t frc_ppm = a->req_frc_ppm;
    float temp_offset = a->req_temp_offset_c;
    uint16_t altitude = a->req_altitude_m;
    a->req_fan_clean = false;
    a->req_cal = false;
    a->req_frc = false;
    unlock(a);
    if (fan) {
        am_sensors_request_fan_clean(&a->sensors);
    }
    if (cal) {
        am_sensors_set_temp_offset(&a->sensors, temp_offset);
        am_sensors_set_altitude(&a->sensors, altitude);
    }
    if (frc) {
        am_sensors_request_frc(&a->sensors, frc_ppm);
    }

    am_sensors_tick(&a->sensors, up); /* 总线访问在锁外，界面不会被卡住 */

    am_values_t v;
    am_sensors_get(&a->sensors, up, &v);

    am_record_t flush[FLUSH_PER_TICK];
    int n_flush = 0;
    uint32_t save_epoch = 0;

    lock(a);
    a->values = v;
    for (int i = 0; i < AM_SENSOR_COUNT; i++) {
        a->sensor_st[i] = *am_sensors_status(&a->sensors, (am_sensor_id_t)i);
    }
    a->bus_fault = am_sensors_bus_fault(&a->sensors);
    a->fan_cleaning = am_sensors_fan_cleaning(&a->sensors, up);
    a->frc = *am_sensors_frc(&a->sensors);
    if (a->req_frc) {
        a->frc.state = AM_FRC_PENDING; /* 执行期间又来了一次请求 */
    }
    a->co2_run_s = am_sensors_co2_run_s(&a->sensors, up);
    a->co2_stable = am_sensors_co2_stable(&a->sensors, up, NULL, NULL);

    uint32_t now = am_clock_now();
    bool synced = am_clock_synced();
    am_record_t rec;
    if (am_history_feed(&a->hist, now, !synced, &v, &rec) && synced && a->store_ok) {
        /* 新记录不直接写卡，而是和对时后待补写的记录走同一个队列，保证文件内按时间升序 */
        am_history_flag_last(&a->hist, AM_REC_UNSAVED);
        a->unsaved++;
    }
    if (a->unsaved > 0) {
        n_flush = am_history_take_flagged(&a->hist, AM_REC_UNSAVED, flush, FLUSH_PER_TICK);
        a->unsaved = (n_flush < FLUSH_PER_TICK || a->unsaved <= (uint32_t)n_flush) ? 0 : a->unsaved - (uint32_t)n_flush;
    }
    if (synced && now / 60u != a->saved_minute) {
        a->saved_minute = now / 60u;
        save_epoch = now;
    }
    unlock(a);

    int written = 0, failed = 0;
    for (int i = 0; i < n_flush; i++) {
        if (am_store_append(&a->store, &flush[i]) == 0) {
            written++;
        } else {
            failed++;
        }
    }
    if (written || failed) {
        lock(a);
        a->store_written += (uint32_t)written;
        a->store_errors += (uint32_t)failed;
        unlock(a);
    }
    if (save_epoch && a->port.save_time) {
        a->port.save_time(a->port.ctx, save_epoch);
    }
}

void am_app_time_synced(am_app_t *a, uint32_t epoch)
{
    lock(a);
    bool first = !am_clock_synced();
    int64_t delta = (int64_t)epoch - (int64_t)am_clock_now();
    am_clock_set(epoch, true);
    if (first) {
        uint32_t fixed = am_history_fix_time(&a->hist, delta, a->store_ok ? AM_REC_UNSAVED : 0);
        if (a->store_ok) {
            a->unsaved += fixed;
        }
    }
    unlock(a);
}

void am_app_get_status(am_app_t *a, am_app_status_t *out)
{
    lock(a);
    out->values = a->values;
    memcpy(out->sensor, a->sensor_st, sizeof(out->sensor));
    out->bus_fault = a->bus_fault;
    out->fan_cleaning = a->fan_cleaning || a->req_fan_clean;
    out->co2_frc = a->frc;
    out->co2_run_s = a->co2_run_s;
    out->co2_stable = a->co2_stable;
    out->uptime_s = am_clock_uptime_s();
    out->epoch = am_clock_now();
    out->time_synced = am_clock_synced();
    out->hist_count = am_history_count(&a->hist);
    out->store_ok = a->store_ok;
    out->store_written = a->store_written;
    out->store_errors = a->store_errors;
    unlock(a);
}

int am_app_series(am_app_t *a, am_metric_t m, uint32_t span_s, float *out, int n)
{
    if (n <= 0 || span_s < (uint32_t)n) {
        return 0;
    }
    lock(a);
    /* 右端对齐到段边界，曲线不会随秒数左右抖动 */
    uint32_t bucket = span_s / (uint32_t)n;
    uint32_t t_end = (am_clock_now() / bucket + 1u) * bucket;
    int filled = am_history_series(&a->hist, m, t_end, bucket * (uint32_t)n, out, n);
    unlock(a);
    return filled;
}

void am_app_stats(am_app_t *a, am_metric_t m, uint32_t span_s, int n, am_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    if (n <= 0 || span_s < (uint32_t)n) {
        return;
    }
    lock(a);
    uint32_t bucket = span_s / (uint32_t)n;
    am_history_stats(&a->hist, m, (am_clock_now() / bucket + 1u) * bucket, bucket * (uint32_t)n, out);
    unlock(a);
}

int am_app_fetch_after(am_app_t *a, uint32_t after_ts, am_record_t *out, int max)
{
    lock(a);
    bool store_ok = a->store_ok;
    uint32_t now = am_clock_now();
    unlock(a);
    int n = 0;
    if (store_ok) {
        n = am_store_read_after(&a->store, after_ts, now, out, max);
    }
    if (n <= 0) {
        lock(a);
        n = am_history_read_after(&a->hist, after_ts, out, max);
        unlock(a);
    }
    return n;
}

uint32_t am_app_latest_ts(am_app_t *a)
{
    lock(a);
    uint32_t ts = am_history_latest_ts(&a->hist);
    unlock(a);
    return ts;
}

void am_app_request_fan_clean(am_app_t *a)
{
    lock(a);
    a->req_fan_clean = true;
    unlock(a);
}

void am_app_request_co2_calibration(am_app_t *a, uint16_t target_ppm)
{
    lock(a);
    a->req_frc = true;
    a->req_frc_ppm = target_ppm;
    a->frc.state = AM_FRC_PENDING;
    unlock(a);
}

void am_app_set_calibration(am_app_t *a, float temp_offset_c, uint16_t altitude_m)
{
    lock(a);
    a->req_temp_offset_c = temp_offset_c;
    a->req_altitude_m = altitude_m;
    a->req_cal = true;
    unlock(a);
}
