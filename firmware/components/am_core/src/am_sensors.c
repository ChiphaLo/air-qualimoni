#include "am_sensors.h"

#include <math.h>
#include <string.h>

#include "scd4x_i2c.h"
#include "sgp41_i2c.h"
#include "sht4x_i2c.h"
#include "sps30_i2c.h"

#define FAIL_LIMIT 5      /* 连续失败这么多次判为离线 */
#define RETRY_S 10        /* 离线后每隔这么久重新探测 */
#define FAN_CLEAN_S 12    /* SPS30 风扇清洁约 10 s，期间不读数 */
#define SPS_STATUS_EVERY_S 60
#define SPS_STATUS_FAST_S 5 /* 有异常迹象时多久看一次自检结果 */
#define BUS_FAIL_TICKS 3  /* 连续这么多秒一次通信都没成功就重建总线；要小于 FAIL_LIMIT，恢复后各传感器不必重新初始化 */
#define BUS_RETRY_S 10

/* 各量的有效期（秒）：超过未更新即视为无效 */
static const uint8_t s_stale_s[AM_M_COUNT] = {
    [AM_M_PM1] = 5, [AM_M_PM25] = 5, [AM_M_PM4] = 5, [AM_M_PM10] = 5, [AM_M_CO2] = 20,
    [AM_M_TEMP] = 5, [AM_M_RH] = 5,  [AM_M_VOC] = 5, [AM_M_NOX] = 5,
};

static void set_val(am_sensors_t *s, am_metric_t m, float v, uint32_t now)
{
    s->val[m] = v;
    s->val_time_s[m] = now;
    s->have |= AM_BIT(m);
}

static void comm_ok(am_sensors_t *s, am_sensor_id_t id, uint32_t now)
{
    s->st[id].err_streak = 0;
    s->st[id].last_ok_s = now;
    s->tick_ok++;
}

static void comm_err(am_sensors_t *s, am_sensor_id_t id, int16_t err, uint32_t now)
{
    am_sensor_status_t *st = &s->st[id];
    st->err_total++;
    st->last_err = err;
    s->tick_fail++;
    if (st->err_streak < UINT16_MAX) {
        st->err_streak++;
    }
    if (st->err_streak >= FAIL_LIMIT) {
        st->state = AM_SS_ERROR;
        s->next_probe_s[id] = now + RETRY_S;
    }
}

static bool offline(const am_sensors_t *s, am_sensor_id_t id)
{
    return s->st[id].state == AM_SS_ABSENT || s->st[id].state == AM_SS_ERROR;
}

static void probe_failed(am_sensors_t *s, am_sensor_id_t id, int16_t err, uint32_t now)
{
    s->st[id].last_err = err;
    s->next_probe_s[id] = now + RETRY_S;
    s->tick_fail++;
}

/* ───────────── SHT40 ───────────── */
static void sht40_tick(am_sensors_t *s, uint32_t now)
{
    const am_sensor_id_t id = AM_SENSOR_SHT40;
    if (offline(s, id)) {
        if (now < s->next_probe_s[id]) {
            return;
        }
        const uint8_t cand[] = {SHT40_I2C_ADDR_44, SHT40_I2C_ADDR_45, 0x46};
        int16_t err = -1;
        for (size_t i = 0; i < sizeof(cand) / sizeof(cand[0]); i++) {
            uint8_t addr = s->cfg.sht_addr ? s->cfg.sht_addr : cand[i];
            uint32_t serial;
            sht4x_init(addr);
            err = sht4x_serial_number(&serial);
            if (err == 0) {
                s->sht_addr_active = addr;
                break;
            }
            if (s->cfg.sht_addr) {
                break;
            }
        }
        if (err != 0) {
            probe_failed(s, id, err, now);
            return;
        }
        s->st[id].state = AM_SS_WARMUP;
        s->st[id].err_streak = 0;
    }
    int32_t t_mdeg, rh_mpct;
    sht4x_init(s->sht_addr_active);
    int16_t err = sht4x_measure_high_precision(&t_mdeg, &rh_mpct);
    if (err != 0) {
        comm_err(s, id, err, now);
        return;
    }
    comm_ok(s, id, now);
    float rh = (float)rh_mpct / 1000.f;
    if (rh < 0.f) {
        rh = 0.f;
    }
    if (rh > 100.f) {
        rh = 100.f;
    }
    set_val(s, AM_M_TEMP, (float)t_mdeg / 1000.f + s->cfg.temp_offset_c, now);
    set_val(s, AM_M_RH, rh, now);
    s->st[id].state = AM_SS_OK;
}

/* ───────────── SGP41 ───────────── */
static void sgp41_tick(am_sensors_t *s, uint32_t now)
{
    const am_sensor_id_t id = AM_SENSOR_SGP41;
    if (offline(s, id)) {
        if (now < s->next_probe_s[id]) {
            return;
        }
        uint16_t serial[3];
        int16_t err = sgp41_get_serial_number(serial);
        if (err != 0) {
            probe_failed(s, id, err, now);
            return;
        }
        s->st[id].state = AM_SS_WARMUP;
        comm_ok(s, id, now);
        /* 通信短暂中断后恢复：传感器多半没有断电，重复预处理会超过手册的 10 s 上限，
         * 算法学到的基线也还有效，所以两者都保留。 */
        bool recent = s->sgp_cond_any && now - s->sgp_cond_last_s < AM_SGP41_RECOND_GAP_S;
        if (!recent) {
            s->sgp_cond_left = AM_SGP41_CONDITIONING_S;
            GasIndexAlgorithm_init(&s->voc, GasIndexAlgorithm_ALGORITHM_TYPE_VOC);
            GasIndexAlgorithm_init(&s->nox, GasIndexAlgorithm_ALGORITHM_TYPE_NOX);
        } else {
            s->sgp_cond_left = 0;
        }
        return; /* 从下一秒开始按 1 Hz 采样 */
    }

    /* 温湿度补偿：有 SHT40 的新鲜读数就用，否则用数据手册给的默认值（25 °C / 50 %RH） */
    uint16_t rh_ticks = 0x8000, t_ticks = 0x6666;
    bool t_fresh = (s->have & AM_BIT(AM_M_TEMP)) && now - s->val_time_s[AM_M_TEMP] <= s_stale_s[AM_M_TEMP];
    bool rh_fresh = (s->have & AM_BIT(AM_M_RH)) && now - s->val_time_s[AM_M_RH] <= s_stale_s[AM_M_RH];
    if (t_fresh && rh_fresh) {
        float t = s->val[AM_M_TEMP] - s->cfg.temp_offset_c; /* 用传感器处的实际温度 */
        float tt = (t + 45.f) * 65535.f / 175.f;
        float rt = s->val[AM_M_RH] * 65535.f / 100.f;
        t_ticks = (uint16_t)(tt < 0.f ? 0.f : (tt > 65535.f ? 65535.f : tt));
        rh_ticks = (uint16_t)(rt < 0.f ? 0.f : (rt > 65535.f ? 65535.f : rt));
    }

    uint16_t sraw_voc = 0, sraw_nox = 0;
    int16_t err;
    if (s->sgp_cond_left > 0) {
        s->sgp_cond_left--; /* 无论成败都计数，保证预处理总时长不超限 */
        s->sgp_cond_any = true;
        s->sgp_cond_last_s = now;
        err = sgp41_execute_conditioning(rh_ticks, t_ticks, &sraw_voc);
        if (err != 0) {
            comm_err(s, id, err, now);
        } else {
            comm_ok(s, id, now);
        }
        return;
    }
    err = sgp41_measure_raw_signals(rh_ticks, t_ticks, &sraw_voc, &sraw_nox);
    if (err != 0) {
        comm_err(s, id, err, now);
        return;
    }
    comm_ok(s, id, now);
    int32_t voc_index = 0, nox_index = 0;
    GasIndexAlgorithm_process(&s->voc, sraw_voc, &voc_index);
    GasIndexAlgorithm_process(&s->nox, sraw_nox, &nox_index);
    /* 算法启动后的头几十秒输出 0，表示还没有结果 */
    if (voc_index > 0) {
        set_val(s, AM_M_VOC, (float)voc_index, now);
        s->st[id].state = AM_SS_OK;
    }
    if (nox_index > 0) {
        set_val(s, AM_M_NOX, (float)nox_index, now);
    }
}

/* ───────────── SCD41 ───────────── */
#define SCD_GAP_S 15 /* 相邻两帧间隔超过这么久就算断档（正常 5 s） */

static void scd_win_clear(am_sensors_t *s)
{
    s->scd_win_n = 0;
    s->scd_win_head = 0;
}

static void scd_win_push(am_sensors_t *s, uint32_t now, uint16_t co2, int32_t t_mdeg)
{
    am_scd_sample_t *p = &s->scd_win[s->scd_win_head];
    p->t_s = now;
    p->co2 = co2;
    p->temp_cc = (int16_t)(t_mdeg / 10);
    s->scd_win_head = (uint8_t)((s->scd_win_head + 1) % AM_SCD_WIN_N);
    if (s->scd_win_n < AM_SCD_WIN_N) {
        s->scd_win_n++;
    }
}

/* 第 i 新的一帧（0 = 最新） */
static const am_scd_sample_t *scd_win_at(const am_sensors_t *s, int i)
{
    return &s->scd_win[(s->scd_win_head + AM_SCD_WIN_N - 1 - i) % AM_SCD_WIN_N];
}

static int16_t scd41_start(am_sensors_t *s)
{
    scd4x_init(s->cfg.scd41_addr ? s->cfg.scd41_addr : SCD41_I2C_ADDR_62);
    (void)scd4x_wake_up(); /* 按手册该命令不应答，忽略返回值 */
    int16_t err = scd4x_stop_periodic_measurement();
    if (err != 0) {
        return err;
    }
    err = scd4x_reinit();
    if (err != 0) {
        return err;
    }
    uint16_t serial[3];
    err = scd4x_get_serial_number(serial, 3);
    if (err != 0) {
        return err;
    }
    /* 只保留人工校准：关闭自动校准（ASC）。ASC 假定每周能接触到约 400 ppm 的新鲜空气，会把人工校准的基线慢慢拉走。
     * 开关要 persist_settings 才能掉电保持，而那块 EEPROM 只保证约 2000 次写入，所以只在传感器里还开着时写一次。
     * 写在设海拔之前：此时 RAM 里的设置刚由 reinit 从 EEPROM 载入，保存时不会把本次的海拔补偿一并固化。 */
    uint16_t asc = 1;
    err = scd4x_get_automatic_self_calibration_enabled(&asc);
    if (err != 0) {
        return err;
    }
    if (asc != 0) {
        err = scd4x_set_automatic_self_calibration_enabled(0);
        if (err == 0) {
            err = scd4x_persist_settings(); /* 驱动内等 800 ms */
        }
        if (err != 0) {
            return err;
        }
        s->scd_asc = AM_SCD_ASC_TURNED_OFF;
    } else if (s->scd_asc == AM_SCD_ASC_UNKNOWN) {
        s->scd_asc = AM_SCD_ASC_OFF;
    }
    if (s->cfg.altitude_m > 0) {
        err = scd4x_set_sensor_altitude(s->cfg.altitude_m);
        if (err != 0) {
            return err;
        }
    }
    return scd4x_start_periodic_measurement();
}

static void frc_done(am_sensors_t *s, am_frc_state_t state, int16_t correction)
{
    s->frc.state = state;
    s->frc.correction_ppm = correction;
    s->frc.seq++;
}

/* 强制校准：停止测量（驱动内等 500 ms）→ FRC（驱动内等 400 ms）→ 重新开始测量 */
static void scd41_frc(am_sensors_t *s, uint32_t now)
{
    const am_sensor_id_t id = AM_SENSOR_SCD41;
    if (s->st[id].state != AM_SS_OK || s->scd_reconfig) {
        frc_done(s, AM_FRC_NO_SENSOR, 0);
        return;
    }
    if (now - s->scd_since_s < AM_FRC_WARMUP_S) {
        frc_done(s, AM_FRC_TOO_EARLY, 0);
        return;
    }
    if (!am_sensors_co2_stable(s, now, NULL, NULL)) {
        frc_done(s, AM_FRC_UNSTABLE, 0);
        return;
    }
    scd4x_init(s->cfg.scd41_addr ? s->cfg.scd41_addr : SCD41_I2C_ADDR_62);
    int16_t err = scd4x_stop_periodic_measurement();
    if (err != 0) {
        comm_err(s, id, err, now);
        frc_done(s, AM_FRC_FAILED, 0);
        return;
    }
    uint16_t raw = 0xFFFF;
    err = scd4x_perform_forced_recalibration(s->frc.target_ppm, &raw);
    int16_t err_start = scd4x_start_periodic_measurement();
    scd_win_clear(s); /* 测量重新开始，稳定判据从头算 */
    if (err_start != 0) {
        comm_err(s, id, err_start, now);
        s->scd_reconfig = true; /* 下一秒走完整的启动流程 */
    } else {
        s->scd_since_s = now;
    }
    s->have &= (uint16_t)~AM_BIT(AM_M_CO2); /* 校准前的读数作废，等校准后的第一帧 */
    if (err != 0) {
        comm_err(s, id, err, now);
    }
    if (err != 0 || raw == 0xFFFF) {
        frc_done(s, AM_FRC_FAILED, 0);
        return;
    }
    frc_done(s, AM_FRC_OK, (int16_t)((int32_t)raw - 0x8000));
}

static void scd41_tick(am_sensors_t *s, uint32_t now)
{
    const am_sensor_id_t id = AM_SENSOR_SCD41;
    if (s->frc_req) {
        s->frc_req = false;
        scd41_frc(s, now);
        return;
    }
    if (offline(s, id) || s->scd_reconfig) {
        if (!s->scd_reconfig && now < s->next_probe_s[id]) {
            return;
        }
        s->scd_reconfig = false;
        scd_win_clear(s);
        int16_t err = scd41_start(s);
        if (err != 0) {
            if (!offline(s, id)) {
                s->st[id].state = AM_SS_ERROR;
            }
            probe_failed(s, id, err, now);
            return;
        }
        s->st[id].state = AM_SS_WARMUP;
        comm_ok(s, id, now);
        s->scd_since_s = now;
        return;
    }
    scd4x_init(s->cfg.scd41_addr ? s->cfg.scd41_addr : SCD41_I2C_ADDR_62);
    bool ready = false;
    int16_t err = scd4x_get_data_ready_status(&ready);
    if (err != 0) {
        comm_err(s, id, err, now);
        return;
    }
    comm_ok(s, id, now);
    if (!ready) {
        return;
    }
    uint16_t co2 = 0;
    int32_t t_mdeg, rh_mpct;
    err = scd4x_read_measurement(&co2, &t_mdeg, &rh_mpct);
    if (err != 0) {
        comm_err(s, id, err, now);
        return;
    }
    if (co2 == 0) {
        return; /* 启动后的第一帧可能为 0 */
    }
    set_val(s, AM_M_CO2, (float)co2, now);
    scd_win_push(s, now, co2, t_mdeg);
    s->st[id].state = AM_SS_OK;
}

/* ───────────── SPS30 ───────────── */
static bool pm_ok(float v)
{
    return isfinite(v) && v >= 0.f && v <= AM_SPS_PM_MAX;
}

static bool pm_jump(const am_sensors_t *s, am_metric_t m, float v)
{
    return (s->have & AM_BIT(m)) && v > 3.f * s->val[m] + 100.f;
}

/* 从任何状态回到测量模式。不用复位命令（0xD304）：它等同重新上电，会重新采样 SEL 脚，
 * 插头接触不良时可能进入 UART 模式，此后 3 脚变成输出，把共用的 SCL 顶住。 */
static int16_t sps30_begin(am_sensors_t *s, uint32_t now)
{
    (void)sps30_stop_measurement(); /* 主控复位而传感器未断电时，它可能还在测量 */
    (void)sps30_clear_device_status_register(); /* 风扇故障位不会自己清除；固件 2.0 以前没有这条命令，失败无妨 */
    int16_t err = sps30_start_measurement(SPS30_OUTPUT_FORMAT_OUTPUT_FORMAT_FLOAT);
    if (err != 0) {
        return err;
    }
    s->sps_settle_until_s = now + AM_SPS_SETTLE_S;
    s->sps_status_next_s = s->sps_settle_until_s; /* 启动阶段的风速标志不算数，稳定后采用数据之前再看 */
    s->sps_restart_at_s = now + AM_SPS_RESTART_GAP_S;
    s->sps_ready_s = now;
    s->sps_bad_n = 0;
    s->sps_jump_n = 0;
    return 0;
}

static void sps30_mark_bad(am_sensors_t *s)
{
    s->st[AM_SENSOR_SPS30].state = AM_SS_BAD_DATA;
    s->have &= (uint16_t)~(AM_BIT(AM_M_PM1) | AM_BIT(AM_M_PM25) | AM_BIT(AM_M_PM4) | AM_BIT(AM_M_PM10));
}

/* 决定一帧读数能不能公布 */
static void sps30_accept(am_sensors_t *s, const float mc[4], uint32_t now)
{
    am_sensor_status_t *st = &s->st[AM_SENSOR_SPS30];
    if ((st->dev_status & AM_SPS30_STATUS_FAULT) || !pm_ok(mc[0]) || !pm_ok(mc[1]) || !pm_ok(mc[2]) || !pm_ok(mc[3])) {
        s->sps_jump_n = 0;
        if (++s->sps_bad_n >= AM_SPS_BAD_LIMIT) {
            s->sps_bad_n = AM_SPS_BAD_LIMIT;
            sps30_mark_bad(s);
        }
        return;
    }
    s->sps_bad_n = 0;
    if ((pm_jump(s, AM_M_PM25, mc[1]) || pm_jump(s, AM_M_PM10, mc[3])) && s->sps_jump_n < AM_SPS_JUMP_HOLD_S) {
        if (s->sps_jump_n++ == 0) {
            s->sps_status_next_s = now + 1; /* 马上看一眼自检结果 */
        }
        return;
    }
    s->sps_jump_n = 0;
    set_val(s, AM_M_PM1, mc[0], now);
    set_val(s, AM_M_PM25, mc[1], now);
    set_val(s, AM_M_PM4, mc[2], now);
    set_val(s, AM_M_PM10, mc[3], now);
    st->state = AM_SS_OK;
}

static void sps30_tick(am_sensors_t *s, uint32_t now)
{
    const am_sensor_id_t id = AM_SENSOR_SPS30;
    sps30_init(s->cfg.sps30_addr ? s->cfg.sps30_addr : SPS30_I2C_ADDR_69);
    if (offline(s, id)) {
        if (now < s->next_probe_s[id]) {
            return;
        }
        uint8_t major, minor;
        int16_t err = sps30_read_firmware_version(&major, &minor);
        if (err != 0) {
            probe_failed(s, id, err, now);
            return;
        }
        err = sps30_begin(s, now);
        if (err != 0) {
            probe_failed(s, id, err, now);
            return;
        }
        s->st[id].state = AM_SS_WARMUP;
        comm_ok(s, id, now);
        return;
    }
    if (s->fan_clean_req) {
        s->fan_clean_req = false;
        int16_t err = sps30_start_fan_cleaning();
        if (err != 0) {
            comm_err(s, id, err, now);
        } else {
            comm_ok(s, id, now);
            s->fan_clean_until_s = now + FAN_CLEAN_S;
            s->sps_ready_s = s->fan_clean_until_s;
        }
        return;
    }
    if (now < s->fan_clean_until_s) {
        return; /* 清洁期间风速异常，读数不可用 */
    }
    uint16_t ready = 0;
    int16_t err = sps30_read_data_ready_flag(&ready);
    if (err != 0) {
        comm_err(s, id, err, now);
        return;
    }
    comm_ok(s, id, now);
    if (now >= s->sps_status_next_s) {
        uint32_t reg = 0;
        if (sps30_read_device_status_register(&reg) == 0) {
            s->st[id].dev_status = reg;
        }
        bool watch = (s->st[id].dev_status & AM_SPS30_STATUS_FAULT) || s->sps_jump_n > 0 || s->st[id].state == AM_SS_BAD_DATA;
        s->sps_status_next_s = now + (watch ? SPS_STATUS_FAST_S : SPS_STATUS_EVERY_S);
    }
    if (ready) {
        float mc[4], nc05, nc1, nc25, nc4, nc10, tps;
        err = sps30_read_measurement_values_float(&mc[0], &mc[1], &mc[2], &mc[3], &nc05, &nc1, &nc25, &nc4, &nc10, &tps);
        if (err != 0) {
            comm_err(s, id, err, now);
            return;
        }
        s->sps_ready_s = now;
        if (now >= s->sps_settle_until_s) {
            sps30_accept(s, mc, now);
        }
    } else if (now - s->sps_ready_s >= AM_SPS_NO_DATA_S) {
        sps30_mark_bad(s); /* 多半是瞬间断电后停在了空闲模式 */
    }
    if (s->st[id].state == AM_SS_BAD_DATA && now >= s->sps_restart_at_s) {
        err = sps30_begin(s, now);
        if (err != 0) {
            comm_err(s, id, err, now);
        }
    }
}

/* ───────────── 总线 ───────────── */
/* 某颗传感器在传输中途掉电或被拔插，可能把 SDA 一直拉低，四颗传感器随之全部失联，而且不会自己恢复。
 * 有通信却连续几秒一次都没成功时，让平台重建总线；拉不开（线仍被短接）就隔一会儿再试。 */
static void bus_check(am_sensors_t *s, uint32_t now)
{
    if (s->tick_ok) {
        s->bus_fail_n = 0;
        s->bus_fault = false;
        return;
    }
    if (s->tick_fail && s->bus_fail_n < BUS_FAIL_TICKS) {
        s->bus_fail_n++;
    }
    if (s->bus_fail_n < BUS_FAIL_TICKS || now < s->bus_retry_s || !s->cfg.bus_recover) {
        return;
    }
    s->bus_retry_s = now + BUS_RETRY_S;
    s->bus_recover_n++;
    bool high = s->cfg.bus_recover();
    s->bus_fault = !high; /* 两根线都正常时是传感器没应答，不算总线故障 */
    for (int id = 0; id < AM_SENSOR_COUNT; id++) {
        if (s->st[id].state != AM_SS_ABSENT) {
            s->bus_fault = true;
        }
        if (high && offline(s, (am_sensor_id_t)id)) {
            s->next_probe_s[id] = now + 1;
        }
    }
}

/* ───────────── 对外接口 ───────────── */
void am_sensors_init(am_sensors_t *s, const am_sensors_cfg_t *cfg)
{
    memset(s, 0, sizeof(*s));
    if (cfg) {
        s->cfg = *cfg;
    }
}

void am_sensors_tick(am_sensors_t *s, uint32_t uptime_s)
{
    s->tick_ok = 0;
    s->tick_fail = 0;
    /* SHT40 在前：给同一秒内的 SGP41 提供补偿数据。SGP41 紧随其后，保持 1 Hz 节拍稳定。 */
    sht40_tick(s, uptime_s);
    sgp41_tick(s, uptime_s);
    scd41_tick(s, uptime_s);
    sps30_tick(s, uptime_s);
    bus_check(s, uptime_s);
}

void am_sensors_get(const am_sensors_t *s, uint32_t uptime_s, am_values_t *out)
{
    out->valid = 0;
    for (int m = 0; m < AM_M_COUNT; m++) {
        out->v[m] = s->val[m];
        if ((s->have & AM_BIT(m)) && uptime_s - s->val_time_s[m] <= s_stale_s[m]) {
            out->valid |= AM_BIT(m);
        }
    }
}

const am_sensor_status_t *am_sensors_status(const am_sensors_t *s, am_sensor_id_t id)
{
    return &s->st[id];
}

bool am_sensors_bus_fault(const am_sensors_t *s)
{
    return s->bus_fault;
}

void am_sensors_set_temp_offset(am_sensors_t *s, float offset_c)
{
    s->cfg.temp_offset_c = offset_c;
}

void am_sensors_set_altitude(am_sensors_t *s, uint16_t altitude_m)
{
    if (s->cfg.altitude_m != altitude_m) {
        s->cfg.altitude_m = altitude_m;
        s->scd_reconfig = true;
    }
}

void am_sensors_request_fan_clean(am_sensors_t *s)
{
    s->fan_clean_req = true;
}

bool am_sensors_fan_cleaning(const am_sensors_t *s, uint32_t uptime_s)
{
    return s->fan_clean_req || uptime_s < s->fan_clean_until_s;
}

void am_sensors_request_frc(am_sensors_t *s, uint16_t target_ppm)
{
    s->frc_req = true;
    s->frc.target_ppm = target_ppm;
    s->frc.state = AM_FRC_PENDING;
}

const am_frc_t *am_sensors_frc(const am_sensors_t *s)
{
    return &s->frc;
}

uint32_t am_sensors_co2_run_s(const am_sensors_t *s, uint32_t uptime_s)
{
    const am_sensor_state_t st = s->st[AM_SENSOR_SCD41].state;
    if ((st != AM_SS_OK && st != AM_SS_WARMUP) || s->scd_reconfig) {
        return 0;
    }
    return uptime_s - s->scd_since_s;
}

bool am_sensors_co2_stable(const am_sensors_t *s, uint32_t uptime_s, float *drift_ppm, float *drift_c)
{
    if (drift_ppm) {
        *drift_ppm = 0.f;
    }
    if (drift_c) {
        *drift_c = 0.f;
    }
    if (s->scd_win_n == 0 || s->scd_reconfig || s->st[AM_SENSOR_SCD41].state != AM_SS_OK) {
        return false;
    }
    const uint32_t t_new = scd_win_at(s, 0)->t_s;
    if (uptime_s - t_new > SCD_GAP_S) {
        return false; /* 读数已经断了 */
    }
    /* 从新往旧找出窗口内的帧，途中不许断档 */
    int n = 0;
    uint32_t prev = t_new;
    for (int i = 0; i < s->scd_win_n; i++) {
        const am_scd_sample_t *p = scd_win_at(s, i);
        if (t_new - p->t_s > AM_FRC_STABLE_WIN_S) {
            break;
        }
        if (prev - p->t_s > SCD_GAP_S) {
            return false;
        }
        prev = p->t_s;
        n++;
    }
    const uint32_t t_old = prev;
    if (t_new - t_old < AM_FRC_STABLE_WIN_S - SCD_GAP_S) {
        return false; /* 窗口还没攒满 */
    }
    float hc = 0.f, ht = 0.f, tc = 0.f, tt = 0.f;
    int nh = 0, nt = 0;
    for (int i = 0; i < n; i++) {
        const am_scd_sample_t *p = scd_win_at(s, i);
        if (p->t_s <= t_old + 60) {
            hc += p->co2;
            ht += p->temp_cc;
            nh++;
        }
        if (p->t_s + 60 >= t_new) {
            tc += p->co2;
            tt += p->temp_cc;
            nt++;
        }
    }
    if (nh < 3 || nt < 3) {
        return false;
    }
    const float dp = tc / nt - hc / nh;
    const float dc = (tt / nt - ht / nh) / 100.f;
    if (drift_ppm) {
        *drift_ppm = dp;
    }
    if (drift_c) {
        *drift_c = dc;
    }
    return fabsf(dp) <= AM_FRC_STABLE_PPM && fabsf(dc) <= AM_FRC_STABLE_C;
}
