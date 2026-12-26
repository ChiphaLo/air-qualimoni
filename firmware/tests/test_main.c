/* 主机单元测试：在 PC 上用假 I2C 总线跑真实的驱动与业务代码。
 * 用法：test_am [临时目录]   返回值 0 = 全部通过 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define rm_dir(p) _rmdir(p)
#else
#include <unistd.h>
#define rm_dir(p) rmdir(p)
#endif

#include "am_app.h"
#include "am_clock.h"
#include "am_fwimg.h"
#include "am_history.h"
#include "am_sensors.h"
#include "am_settings.h"
#include "am_store.h"
#include "am_upload.h"
#include "fake_bus.h"

static int g_checks, g_fails;
void test_fbswap(int *checks, int *fails);

static void test_display_swap(void)
{
    test_fbswap(&g_checks, &g_fails);
}
static const char *g_tmp = "test_tmp";

#define CHECK(c)                                                    \
    do {                                                            \
        g_checks++;                                                 \
        if (!(c)) {                                                 \
            g_fails++;                                              \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);   \
        }                                                           \
    } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(fabs((double)(a) - (double)(b)) <= (double)(eps))
#define RUN(fn)                \
    do {                       \
        int f0 = g_fails;      \
        fn();                  \
        printf("%-4s %s\n", g_fails == f0 ? "ok" : "FAIL", #fn); \
    } while (0)

/* ───────── 虚拟时钟 ───────── */
static int64_t g_ms;

static int64_t uptime_ms(void)
{
    return g_ms;
}

static void run_sensors(am_sensors_t *s, uint32_t from, uint32_t to)
{
    for (uint32_t t = from; t <= to; t++) {
        am_sensors_tick(s, t);
    }
}

static bool valid(const am_sensors_t *s, uint32_t now, am_metric_t m)
{
    am_values_t v;
    am_sensors_get(s, now, &v);
    return (v.valid & AM_BIT(m)) != 0;
}

static float value(const am_sensors_t *s, uint32_t now, am_metric_t m)
{
    am_values_t v;
    am_sensors_get(s, now, &v);
    return v.v[m];
}

/* ───────── 分级与日历 ───────── */
static void test_level(void)
{
    CHECK(am_level_of(AM_M_PM25, 10.f) == AM_LVL_GOOD);
    CHECK(am_level_of(AM_M_PM25, 35.f) == AM_LVL_FAIR);
    CHECK(am_level_of(AM_M_PM25, 80.f) == AM_LVL_POOR);
    CHECK(am_level_of(AM_M_PM25, 200.f) == AM_LVL_BAD);
    CHECK(am_level_of(AM_M_CO2, 799.f) == AM_LVL_GOOD);
    CHECK(am_level_of(AM_M_CO2, 1500.f) == AM_LVL_POOR);
    CHECK(am_level_of(AM_M_TEMP, 22.f) == AM_LVL_GOOD);
    CHECK(am_level_of(AM_M_TEMP, 27.f) == AM_LVL_FAIR);
    CHECK(am_level_of(AM_M_TEMP, 35.f) == AM_LVL_POOR);
    CHECK(am_level_of(AM_M_RH, 20.f) == AM_LVL_POOR);
    CHECK(am_level_of(AM_M_CO2, NAN) == AM_LVL_UNKNOWN);
    CHECK(am_score_of(AM_M_CO2, NAN) == -1);
    /* 评分随浓度单调不增，且始终落在 0–100 */
    int prev = 101;
    for (float v = 0.f; v < 6000.f; v += 37.f) {
        int sc = am_score_of(AM_M_CO2, v);
        CHECK(sc >= 0 && sc <= 100 && sc <= prev);
        prev = sc;
    }

    am_values_t s = {0};
    am_metric_t worst = AM_M_COUNT;
    CHECK(am_level_overall(&s, &worst) == AM_LVL_UNKNOWN);
    CHECK(am_score_overall(&s) == -1);
    s.v[AM_M_PM25] = 10.f;
    s.v[AM_M_CO2] = 1500.f;
    s.v[AM_M_TEMP] = 40.f; /* 温度不参与综合分级 */
    s.valid = AM_BIT(AM_M_PM25) | AM_BIT(AM_M_CO2) | AM_BIT(AM_M_TEMP);
    CHECK(am_level_overall(&s, &worst) == AM_LVL_POOR);
    CHECK(worst == AM_M_CO2);
    CHECK(am_score_overall(&s) == am_score_of(AM_M_CO2, 1500.f));
    s.valid = AM_BIT(AM_M_PM25); /* 无效的量即使数值很差也不能计入 */
    CHECK(am_level_overall(&s, &worst) == AM_LVL_GOOD);

    int y, mo, d, h, mi, se;
    am_civil_from_ts(0, &y, &mo, &d, &h, &mi, &se);
    CHECK(y == 1970 && mo == 1 && d == 1 && h == 0 && mi == 0 && se == 0);
    am_civil_from_ts(951782400u, &y, &mo, &d, NULL, NULL, NULL);
    CHECK(y == 2000 && mo == 2 && d == 29);
    am_civil_from_ts(AM_EPOCH_FALLBACK, &y, &mo, &d, &h, &mi, &se);
    CHECK(y == 2026 && mo == 1 && d == 1 && h == 0 && mi == 0 && se == 0);
    am_civil_from_ts(4102444799u, &y, &mo, &d, &h, &mi, &se);
    CHECK(y == 2099 && mo == 12 && d == 31 && h == 23 && mi == 59 && se == 59);
}

static void test_clock(void)
{
    g_ms = 5000;
    am_clock_init(uptime_ms);
    CHECK(!am_clock_synced());
    CHECK(am_clock_uptime_s() == 5);
    am_clock_set(1000000, false);
    g_ms = 12999;
    CHECK(am_clock_now() == 1000007);
    CHECK(!am_clock_synced());
    am_clock_set(2000000, true);
    g_ms += 3000;
    CHECK(am_clock_now() == 2000003);
    CHECK(am_clock_synced());
}

static void test_settings(void)
{
    am_settings_t s;
    am_settings_defaults(&s);
    CHECK(s.brightness == 70 && s.tz_min == 480 && s.upload_en);
    memset(s.wifi_ssid, 'A', sizeof(s.wifi_ssid));
    s.brightness = 0;
    s.temp_offset_centi = -5000;
    s.altitude_m = 9000;
    s.tz_min = 5000;
    am_settings_sanitize(&s);
    CHECK(strlen(s.wifi_ssid) == 32);
    CHECK(s.brightness == 10);
    CHECK(s.temp_offset_centi == -1000);
    CHECK(s.altitude_m == 5000);
    CHECK(s.tz_min == 480);
}

/* ───────── 传感器 ───────── */
/* ───────── 固件升级 ───────── */
static const char *g_fw_bin; /* 命令行可给一个真实编译出来的镜像 */

static void fake_image(uint8_t h[AM_FWIMG_HEAD], uint16_t chip, const char *project, const char *ver)
{
    memset(h, 0, AM_FWIMG_HEAD);
    h[0] = 0xE9;
    h[12] = (uint8_t)chip;
    h[13] = (uint8_t)(chip >> 8);
    memcpy(h + 32, "\x32\x54\xCD\xAB", 4);
    snprintf((char *)h + 48, 32, "%s", ver);
    snprintf((char *)h + 80, 32, "%s", project);
}

static void test_fw_image(void)
{
    uint8_t h[AM_FWIMG_HEAD];
    char v[32] = "";
    fake_image(h, AM_FWIMG_CHIP_P4, "air_monitor", "0.2.0");
    CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "air_monitor", v) == AM_FWIMG_OK && strcmp(v, "0.2.0") == 0);
    CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "air_monitor", NULL) == AM_FWIMG_OK);
    CHECK(am_fwimg_check(h, 9, "air_monitor", v) == AM_FWIMG_WRONG_CHIP);
    CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "other", v) == AM_FWIMG_WRONG_PROJECT);
    h[32] ^= 1; /* 没有应用描述：bootloader 就是这样 */
    CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "air_monitor", v) == AM_FWIMG_NOT_APP);
    fake_image(h, AM_FWIMG_CHIP_P4, "air_monitor", "0.2.0");
    h[0] = 'P'; /* 比如选了一张 PNG 或 ZIP */
    CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "air_monitor", v) == AM_FWIMG_NOT_APP);
    fake_image(h, AM_FWIMG_CHIP_P4, "air_monitor", "0.2.0");
    memset(h + 48, 'A', 32); /* 版本号没有结尾：不能越界当字符串用 */
    CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "air_monitor", v) == AM_FWIMG_NOT_APP);
    fake_image(h, AM_FWIMG_CHIP_P4, "air_monitor", "");
    CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "air_monitor", v) == AM_FWIMG_NOT_APP);

    if (g_fw_bin) {
        FILE *f = fopen(g_fw_bin, "rb");
        CHECK(f && fread(h, 1, sizeof(h), f) == sizeof(h));
        if (f) {
            fclose(f);
        }
        CHECK(am_fwimg_check(h, AM_FWIMG_CHIP_P4, "air_monitor", v) == AM_FWIMG_OK);
        printf("     %s：版本 %s\n", g_fw_bin, v);
    }
}

static void test_fw_version_url(void)
{
    CHECK(am_version_cmp("0.2.0", "0.1.9") > 0);
    CHECK(am_version_cmp("0.2.10", "0.2.9") > 0);
    CHECK(am_version_cmp("0.2.0", "0.2.0") == 0);
    CHECK(am_version_cmp("0.2", "0.2.0") == 0);
    CHECK(am_version_cmp("0.2.0-test", "0.2.0") == 0);
    CHECK(am_version_cmp("0.1.1", "0.2.0") < 0);
    CHECK(am_version_cmp("1.0.0", "0.99.99") > 0);
    CHECK(am_version_cmp("", "0.1.0") < 0);
    char v[16];
    CHECK(am_fw_tag_version("https://github.com/a/b/releases/tag/v0.3.10", v, sizeof(v)) && strcmp(v, "0.3.10") == 0);
    CHECK(am_fw_tag_version("https://github.com/a/b/releases/tag/1.0.0?x=1", v, sizeof(v)) && strcmp(v, "1.0.0") == 0);
    CHECK(!am_fw_tag_version("https://github.com/a/b/releases", v, sizeof(v))); /* 还没有发布过 */
    CHECK(!am_fw_tag_version("https://github.com/a/b/releases/tag/nightly", v, sizeof(v)));
    CHECK(!am_fw_tag_version("https://github.com/a/b/releases/tag/v", v, sizeof(v)));
    CHECK(!am_fw_tag_version("https://github.com/a/b/releases/tag/v0.3.0-very-long", v, 8));
}

/* ───────── 传感器 ───────── */
static void test_sensors_happy(void)
{
    fake_bus_reset();
    g_fake.temp_c = 23.5f;
    g_fake.rh = 41.f;
    am_sensors_cfg_t cfg = {0};
    cfg.temp_offset_c = -1.5f;
    am_sensors_t s;
    am_sensors_init(&s, &cfg);

    for (int id = 0; id < AM_SENSOR_COUNT; id++) {
        CHECK(am_sensors_status(&s, (am_sensor_id_t)id)->state == AM_SS_ABSENT);
    }
    CHECK(!valid(&s, 0, AM_M_TEMP));

    run_sensors(&s, 0, 0);
    CHECK(valid(&s, 0, AM_M_TEMP) && valid(&s, 0, AM_M_RH));
    CHECK_NEAR(value(&s, 0, AM_M_TEMP), 22.0f, 0.01f); /* 23.5 − 1.5 */
    CHECK_NEAR(value(&s, 0, AM_M_RH), 41.0f, 0.01f);
    CHECK(am_sensors_status(&s, AM_SENSOR_SHT40)->state == AM_SS_OK);
    CHECK(am_sensors_status(&s, AM_SENSOR_SGP41)->state == AM_SS_WARMUP);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_WARMUP);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->state == AM_SS_WARMUP);
    CHECK(!valid(&s, 0, AM_M_PM25) && !valid(&s, 0, AM_M_CO2) && !valid(&s, 0, AM_M_VOC));

    run_sensors(&s, 1, 2);
    CHECK(!valid(&s, 2, AM_M_PM25)); /* 风扇还没稳定，读数先丢弃 */

    run_sensors(&s, 3, 6);
    CHECK(valid(&s, 6, AM_M_CO2));
    CHECK_NEAR(value(&s, 6, AM_M_CO2), 600.f, 0.5f);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_OK);

    /* SGP41：预处理恰好 10 次，之后才开始常规采样 */
    run_sensors(&s, 7, 10);
    CHECK(g_fake.sgp_cond_count == 10 && g_fake.sgp_raw_count == 0);
    run_sensors(&s, 11, 11);
    CHECK(g_fake.sgp_cond_count == 10 && g_fake.sgp_raw_count == 1);
    /* 补偿值用的是传感器处的实际温湿度（不含校准偏移） */
    CHECK_NEAR(g_fake.sgp_last_t_ticks, (23.5 + 45.0) * 65535.0 / 175.0, 4);
    CHECK_NEAR(g_fake.sgp_last_rh_ticks, 41.0 * 65535.0 / 100.0, 4);
    CHECK(!valid(&s, 11, AM_M_VOC));

    run_sensors(&s, 12, AM_SPS_SETTLE_S - 1);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->state == AM_SS_WARMUP);
    CHECK(!valid(&s, AM_SPS_SETTLE_S - 1, AM_M_PM25));
    run_sensors(&s, AM_SPS_SETTLE_S, AM_SPS_SETTLE_S);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->state == AM_SS_OK);
    CHECK_NEAR(value(&s, AM_SPS_SETTLE_S, AM_M_PM1), 5.f, 1e-4f);
    CHECK_NEAR(value(&s, AM_SPS_SETTLE_S, AM_M_PM25), 8.f, 1e-4f);
    CHECK_NEAR(value(&s, AM_SPS_SETTLE_S, AM_M_PM4), 9.f, 1e-4f);
    CHECK_NEAR(value(&s, AM_SPS_SETTLE_S, AM_M_PM10), 10.f, 1e-4f);

    run_sensors(&s, AM_SPS_SETTLE_S + 1, 120);
    CHECK(g_fake.sgp_cond_count == 10);
    CHECK(g_fake.sgp_raw_count == 110);
    CHECK(valid(&s, 120, AM_M_VOC) && valid(&s, 120, AM_M_NOX));
    CHECK(value(&s, 120, AM_M_VOC) >= 1.f && value(&s, 120, AM_M_VOC) <= 500.f);
    CHECK(value(&s, 120, AM_M_NOX) >= 1.f && value(&s, 120, AM_M_NOX) <= 500.f);
    CHECK(am_sensors_status(&s, AM_SENSOR_SGP41)->state == AM_SS_OK);
    for (int id = 0; id < AM_SENSOR_COUNT; id++) {
        CHECK(am_sensors_status(&s, (am_sensor_id_t)id)->err_total == 0);
    }
    CHECK(g_fake.sps_start_count == 1 && g_fake.scd_start_count == 1);

    /* 环境变化能跟上 */
    g_fake.co2_ppm = 1450.f;
    g_fake.pm25 = 88.f;
    run_sensors(&s, 121, 130);
    CHECK_NEAR(value(&s, 130, AM_M_CO2), 1450.f, 0.5f);
    CHECK_NEAR(value(&s, 130, AM_M_PM25), 88.f, 1e-3f);
}

static void test_sensors_default_compensation(void)
{
    fake_bus_reset();
    g_fake.present[FAKE_SHT40] = false;
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 12);
    CHECK(am_sensors_status(&s, AM_SENSOR_SHT40)->state == AM_SS_ABSENT);
    CHECK(!valid(&s, 12, AM_M_TEMP));
    CHECK(g_fake.sgp_raw_count == 2);
    CHECK(g_fake.sgp_last_rh_ticks == 0x8000 && g_fake.sgp_last_t_ticks == 0x6666);
}

static void test_sensors_absent_then_plugged(void)
{
    fake_bus_reset();
    g_fake.present[FAKE_SPS30] = false;
    g_fake.present[FAKE_SCD41] = false;
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 30);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->state == AM_SS_ABSENT);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_ABSENT);
    CHECK(!valid(&s, 30, AM_M_PM25) && !valid(&s, 30, AM_M_CO2));
    CHECK(valid(&s, 30, AM_M_TEMP)); /* 其余传感器不受影响 */
    /* 缺席的器件每 10 s 才探测一次，不会拖慢 1 Hz 的节拍 */
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->err_total == 0);

    g_fake.present[FAKE_SPS30] = true;
    g_fake.present[FAKE_SCD41] = true;
    run_sensors(&s, 31, 75);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->state == AM_SS_OK);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_OK);
    CHECK(valid(&s, 75, AM_M_PM25) && valid(&s, 75, AM_M_CO2));
}

/* ── SPS30 接触不良 ── */
static am_sensor_state_t sps_state(const am_sensors_t *s)
{
    return am_sensors_status(s, AM_SENSOR_SPS30)->state;
}

/* 现场照片里的 2941.6 µg/m³：通信正常，数值超出手册量程，不能显示成正常读数 */
static void test_sps30_out_of_range(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 100);
    CHECK(valid(&s, 100, AM_M_PM25) && g_fake.sps_start_count == 1);

    g_fake.pm25 = 2941.6f;
    run_sensors(&s, 101, 102);
    CHECK_NEAR(value(&s, 102, AM_M_PM25), 8.f, 1e-4f); /* 一两帧坏数据：不采用，也不报故障 */
    CHECK(sps_state(&s) == AM_SS_OK);
    run_sensors(&s, 103, 103);
    CHECK(sps_state(&s) == AM_SS_BAD_DATA);
    CHECK(!valid(&s, 103, AM_M_PM25) && !valid(&s, 103, AM_M_PM1) && !valid(&s, 103, AM_M_PM10));
    CHECK(g_fake.sps_start_count == 2); /* 立即尝试重新启动测量 */
    CHECK(valid(&s, 103, AM_M_TEMP));

    /* 一直坏着：保持"数据异常"，每 60 s 才重试一次 */
    run_sensors(&s, 104, 103 + 10 * AM_SPS_RESTART_GAP_S);
    CHECK(sps_state(&s) == AM_SS_BAD_DATA);
    CHECK(g_fake.sps_start_count == 12);
    CHECK(!valid(&s, 703, AM_M_PM25));

    g_fake.pm25 = 8.f;
    run_sensors(&s, 704, 740);
    CHECK(sps_state(&s) == AM_SS_OK);
    CHECK_NEAR(value(&s, 740, AM_M_PM25), 8.f, 1e-4f);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->err_total == 0);
}

/* 瞬间断电：传感器复位后停在空闲模式，照常应答，但再也没有新数据 */
static void test_sps30_silent_reset(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 100);
    g_fake.sps_measuring = false;
    run_sensors(&s, 101, 100 + AM_SPS_NO_DATA_S - 1);
    CHECK(sps_state(&s) == AM_SS_OK && g_fake.sps_start_count == 1); /* 每周的自动清洁也会停 10 s，不能误判 */
    CHECK(!valid(&s, 114, AM_M_PM25));
    run_sensors(&s, 115, 115);
    CHECK(sps_state(&s) == AM_SS_BAD_DATA && g_fake.sps_start_count == 2);
    run_sensors(&s, 116, 115 + AM_SPS_SETTLE_S);
    CHECK(sps_state(&s) == AM_SS_OK && valid(&s, 145, AM_M_PM25));
}

/* 量程以内的突跳：先扣住，持续下去才当真 */
static void test_sps30_jump_hold(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 100);
    g_fake.pm25 = 400.f;
    run_sensors(&s, 101, 103);
    CHECK_NEAR(value(&s, 103, AM_M_PM25), 8.f, 1e-4f);
    g_fake.pm25 = 8.f;
    run_sensors(&s, 104, 104);
    CHECK_NEAR(value(&s, 104, AM_M_PM25), 8.f, 1e-4f);
    CHECK(sps_state(&s) == AM_SS_OK && g_fake.sps_start_count == 1);

    g_fake.pm25 = 400.f; /* 真的起烟了 */
    run_sensors(&s, 105, 104 + AM_SPS_JUMP_HOLD_S);
    CHECK(!valid(&s, 114, AM_M_PM25));
    run_sensors(&s, 115, 115);
    CHECK_NEAR(value(&s, 115, AM_M_PM25), 400.f, 1e-3f);
    CHECK(sps_state(&s) == AM_SS_OK);
}

static void test_sps30_fan_fault(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 40);
    g_fake.sps_status = AM_SPS30_STATUS_SPEED;
    run_sensors(&s, 41, 95); /* 平时每 60 s 看一次自检结果 */
    CHECK(sps_state(&s) == AM_SS_BAD_DATA && !valid(&s, 95, AM_M_PM25));
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->dev_status == AM_SPS30_STATUS_SPEED);
    CHECK(g_fake.sps_clear_count == 2);
    g_fake.sps_status = 0;
    run_sensors(&s, 96, 130);
    CHECK(sps_state(&s) == AM_SS_OK && valid(&s, 130, AM_M_PM25));
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->dev_status == 0);
}

/* ── 整条总线 ── */
/* SDA 被拉住：三秒内重建总线，四颗传感器都不必重新初始化 */
static void test_bus_stuck_recovery(void)
{
    fake_bus_reset();
    am_sensors_cfg_t cfg = {.bus_recover = fake_bus_recover};
    am_sensors_t s;
    am_sensors_init(&s, &cfg);
    run_sensors(&s, 0, 100);
    CHECK(g_fake.bus_recover_count == 0);
    g_fake.bus_low = true;
    run_sensors(&s, 101, 103);
    CHECK(g_fake.bus_recover_count == 1 && am_sensors_bus_fault(&s));
    run_sensors(&s, 104, 110);
    CHECK(!am_sensors_bus_fault(&s) && g_fake.bus_recover_count == 1);
    for (int id = 0; id < AM_SENSOR_COUNT; id++) {
        CHECK(am_sensors_status(&s, (am_sensor_id_t)id)->state == AM_SS_OK);
    }
    CHECK(g_fake.sps_start_count == 1 && g_fake.scd_start_count == 1 && g_fake.sgp_cond_count == 10);
    CHECK(valid(&s, 110, AM_M_PM25) && valid(&s, 110, AM_M_CO2) && valid(&s, 110, AM_M_VOC));
}

/* 线一直被短接：报总线故障并定期重试，插好之后自己恢复 */
static void test_bus_shorted(void)
{
    fake_bus_reset();
    am_sensors_cfg_t cfg = {.bus_recover = fake_bus_recover};
    am_sensors_t s;
    am_sensors_init(&s, &cfg);
    run_sensors(&s, 0, 100);
    g_fake.bus_shorted = true;
    run_sensors(&s, 101, 700);
    CHECK(am_sensors_bus_fault(&s));
    CHECK(g_fake.bus_recover_count >= 55 && g_fake.bus_recover_count <= 60); /* 每 10 s 一次 */
    for (int id = 0; id < AM_SENSOR_COUNT; id++) {
        CHECK(am_sensors_status(&s, (am_sensor_id_t)id)->state == AM_SS_ERROR);
    }
    CHECK(!valid(&s, 700, AM_M_TEMP) && !valid(&s, 700, AM_M_CO2));
    g_fake.bus_shorted = false;
    run_sensors(&s, 701, 715);
    CHECK(!am_sensors_bus_fault(&s));
    CHECK(valid(&s, 715, AM_M_TEMP));
    run_sensors(&s, 716, 800); /* SGP41 掉线太久，要重新预热约 1 分钟 */
    for (int id = 0; id < AM_SENSOR_COUNT; id++) {
        CHECK(am_sensors_status(&s, (am_sensor_id_t)id)->state == AM_SS_OK);
    }
    CHECK(g_fake.scd_frc_count == 0);
}

/* 只有一颗坏：不碰总线，也不报总线故障 */
static void test_bus_single_sensor_loss(void)
{
    fake_bus_reset();
    am_sensors_cfg_t cfg = {.bus_recover = fake_bus_recover};
    am_sensors_t s;
    am_sensors_init(&s, &cfg);
    run_sensors(&s, 0, 60);
    g_fake.present[FAKE_SPS30] = false;
    run_sensors(&s, 61, 300);
    CHECK(sps_state(&s) == AM_SS_ERROR);
    CHECK(g_fake.bus_recover_count == 0 && !am_sensors_bus_fault(&s));
    CHECK(valid(&s, 300, AM_M_TEMP) && valid(&s, 300, AM_M_CO2) && valid(&s, 300, AM_M_VOC));
}

static void test_sensors_dropout_recovery(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 60);
    CHECK(valid(&s, 60, AM_M_CO2));

    g_fake.present[FAKE_SCD41] = false;
    run_sensors(&s, 61, 64);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_OK); /* 4 次失败还不算离线 */
    run_sensors(&s, 65, 65);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_ERROR);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->err_total == 5);
    CHECK(valid(&s, 65, AM_M_CO2));  /* 最后一帧还在 20 s 有效期内 */
    run_sensors(&s, 66, 90);
    CHECK(!valid(&s, 90, AM_M_CO2)); /* 过期后不再当作有效值 */

    g_fake.present[FAKE_SCD41] = true;
    g_fake.scd_periodic = false; /* 模拟传感器重新上电 */
    run_sensors(&s, 91, 115);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_OK);
    CHECK(valid(&s, 115, AM_M_CO2));
    CHECK(g_fake.scd_start_count == 2);
}

static void test_sensors_crc_error(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 20);
    CHECK(valid(&s, 20, AM_M_TEMP));

    g_fake.bad_crc[FAKE_SHT40] = true;
    g_fake.temp_c = 80.f; /* 校验错的帧里的数值绝不能被采用 */
    run_sensors(&s, 21, 23);
    CHECK(am_sensors_status(&s, AM_SENSOR_SHT40)->err_total == 3);
    CHECK_NEAR(value(&s, 23, AM_M_TEMP), 25.f, 0.01f);
    run_sensors(&s, 24, 30);
    CHECK(!valid(&s, 30, AM_M_TEMP));
    CHECK(am_sensors_status(&s, AM_SENSOR_SHT40)->state == AM_SS_ERROR);

    g_fake.bad_crc[FAKE_SHT40] = false;
    g_fake.temp_c = 26.f;
    run_sensors(&s, 31, 45);
    CHECK(am_sensors_status(&s, AM_SENSOR_SHT40)->state == AM_SS_OK);
    CHECK_NEAR(value(&s, 45, AM_M_TEMP), 26.f, 0.01f);
}

static void test_sgp41_conditioning_limit(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);

    /* 预处理中途通信出错：次数照样计入，总数不超过 10 */
    run_sensors(&s, 0, 4);
    g_fake.bad_crc[FAKE_SGP41] = true;
    run_sensors(&s, 5, 7);
    g_fake.bad_crc[FAKE_SGP41] = false;
    run_sensors(&s, 8, 60);
    CHECK(g_fake.sgp_cond_count == 10);

    /* 短暂掉线后恢复：不重复预处理，算法状态保留 */
    g_fake.present[FAKE_SGP41] = false;
    run_sensors(&s, 61, 90);
    CHECK(am_sensors_status(&s, AM_SENSOR_SGP41)->state == AM_SS_ERROR);
    g_fake.present[FAKE_SGP41] = true;
    run_sensors(&s, 91, 110);
    CHECK(g_fake.sgp_cond_count == 10);
    CHECK(valid(&s, 110, AM_M_VOC));

    /* 长时间掉线（多半是重新上电）：重新预处理一轮，同样是 10 次 */
    g_fake.present[FAKE_SGP41] = false;
    run_sensors(&s, 111, 500);
    g_fake.present[FAKE_SGP41] = true;
    run_sensors(&s, 501, 560);
    CHECK(g_fake.sgp_cond_count == 20);
}

static void test_sensors_warm_restart(void)
{
    /* 主控复位而传感器没断电：SPS30 仍在测量、SCD41 仍在周期测量，启动流程要能接管 */
    fake_bus_reset();
    g_fake.sps_measuring = true;
    g_fake.scd_periodic = true;
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, AM_SPS_SETTLE_S);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->state == AM_SS_OK);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_OK);
    CHECK(g_fake.sps_start_count == 1 && g_fake.scd_start_count == 1);
}

static void test_sensors_sht_alt_addr(void)
{
    for (uint8_t addr = 0x45; addr <= 0x46; addr++) {
        fake_bus_reset();
        g_fake.sht_addr = addr;
        am_sensors_t s;
        am_sensors_init(&s, NULL);
        run_sensors(&s, 0, 2);
        CHECK(am_sensors_status(&s, AM_SENSOR_SHT40)->state == AM_SS_OK);
        CHECK(s.sht_addr_active == addr);
    }
}

static void test_sensors_fan_clean_and_altitude(void)
{
    fake_bus_reset();
    am_sensors_cfg_t cfg = {0};
    cfg.altitude_m = 300;
    am_sensors_t s;
    am_sensors_init(&s, &cfg);
    run_sensors(&s, 0, 20);
    CHECK(g_fake.scd_altitude == 300);

    am_sensors_request_fan_clean(&s);
    CHECK(am_sensors_fan_cleaning(&s, 20));
    run_sensors(&s, 21, 21);
    CHECK(g_fake.sps_fan_clean_count == 1);
    run_sensors(&s, 22, 30);
    CHECK(am_sensors_fan_cleaning(&s, 30));
    CHECK(!valid(&s, 30, AM_M_PM25)); /* 清洁期间读数不可用 */
    run_sensors(&s, 31, 40);
    CHECK(!am_sensors_fan_cleaning(&s, 40));
    CHECK(valid(&s, 40, AM_M_PM25));
    CHECK(g_fake.sps_fan_clean_count == 1);

    am_sensors_set_altitude(&s, 1200);
    run_sensors(&s, 41, 50);
    CHECK(g_fake.scd_altitude == 1200);
    CHECK(g_fake.scd_start_count == 2);
    CHECK(valid(&s, 50, AM_M_CO2));

    g_fake.sps_status = AM_SPS30_STATUS_FAN;
    run_sensors(&s, 51, 130);
    CHECK(am_sensors_status(&s, AM_SENSOR_SPS30)->dev_status == AM_SPS30_STATUS_FAN);
    CHECK(!valid(&s, 130, AM_M_PM25)); /* 风扇不转时的读数不可信 */
}

static void test_sensors_co2_frc(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    run_sensors(&s, 0, 20);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_OK);
    CHECK(am_sensors_co2_run_s(&s, 20) == 20);

    /* 连续测量不足 3 分钟：不碰传感器 */
    am_sensors_request_frc(&s, 430);
    CHECK(am_sensors_frc(&s)->state == AM_FRC_PENDING);
    run_sensors(&s, 21, 21);
    const am_frc_t *f = am_sensors_frc(&s);
    CHECK(f->state == AM_FRC_TOO_EARLY && f->seq == 1);
    CHECK(g_fake.scd_frc_count == 0 && g_fake.scd_periodic);

    /* 正常校准：停测量 → FRC → 重新测量；旧读数作废，新读数按校准后的值 */
    run_sensors(&s, 22, 200);
    CHECK(valid(&s, 200, AM_M_CO2));
    const uint32_t starts = g_fake.scd_start_count;
    am_sensors_request_frc(&s, 430);
    run_sensors(&s, 201, 201);
    CHECK(f->state == AM_FRC_OK && f->seq == 2 && f->target_ppm == 430);
    CHECK(f->correction_ppm == 430 - 600);
    CHECK(g_fake.scd_frc_count == 1 && g_fake.scd_frc_target == 430);
    CHECK(g_fake.scd_periodic && g_fake.scd_start_count == starts + 1);
    CHECK(!valid(&s, 201, AM_M_CO2));
    CHECK(am_sensors_co2_run_s(&s, 201) == 0);
    run_sensors(&s, 202, 215);
    CHECK(valid(&s, 215, AM_M_CO2));
    CHECK_NEAR(value(&s, 215, AM_M_CO2), 430.f, 0.5f);
    CHECK(am_sensors_status(&s, AM_SENSOR_SCD41)->state == AM_SS_OK);

    /* 刚校准完不能马上再校准 */
    am_sensors_request_frc(&s, 430);
    run_sensors(&s, 216, 216);
    CHECK(f->state == AM_FRC_TOO_EARLY && g_fake.scd_frc_count == 1);

    /* 传感器返回 0xFFFF：报失败，测量照常恢复 */
    g_fake.scd_frc_fail = true;
    run_sensors(&s, 217, 400);
    am_sensors_request_frc(&s, 430);
    run_sensors(&s, 401, 401);
    CHECK(f->state == AM_FRC_FAILED && f->seq == 4 && g_fake.scd_frc_count == 2);
    CHECK(g_fake.scd_periodic);
    run_sensors(&s, 402, 420);
    CHECK(valid(&s, 420, AM_M_CO2));

    /* 传感器不在线 */
    g_fake.present[FAKE_SCD41] = false;
    run_sensors(&s, 421, 450);
    am_sensors_request_frc(&s, 430);
    run_sensors(&s, 451, 451);
    CHECK(f->state == AM_FRC_NO_SENSOR && f->seq == 5 && g_fake.scd_frc_count == 2);
}

/* 自动校准：出厂开着的关掉并保存一次；重启后不再重复写 EEPROM；海拔补偿不被一并固化 */
static void test_sensors_asc_off(void)
{
    fake_bus_reset();
    am_sensors_cfg_t cfg = {0};
    cfg.altitude_m = 300;
    am_sensors_t s;
    am_sensors_init(&s, &cfg);
    run_sensors(&s, 0, 20);
    CHECK(g_fake.scd_asc == 0 && g_fake.scd_asc_saved == 0);
    CHECK(g_fake.scd_persist_count == 1 && g_fake.scd_persist_altitude == 0);
    CHECK(g_fake.scd_altitude == 300);
    CHECK(s.scd_asc == AM_SCD_ASC_TURNED_OFF);
    CHECK(valid(&s, 20, AM_M_CO2));

    /* 主控重启、传感器没断电：设置从 EEPROM 重新载入，自动校准仍是关的 */
    am_sensors_init(&s, &cfg);
    run_sensors(&s, 0, 20);
    CHECK(g_fake.scd_persist_count == 1 && g_fake.scd_asc == 0);
    CHECK(s.scd_asc == AM_SCD_ASC_OFF);

    /* 改海拔会重新走启动流程，也不再写 EEPROM */
    am_sensors_set_altitude(&s, 800);
    run_sensors(&s, 21, 30);
    CHECK(g_fake.scd_altitude == 800 && g_fake.scd_persist_count == 1);
}

/* 校准前的稳定判据：刚拿到室外读数还在下滑、温度还在降时不许校准；稳定 3 分钟后才放行 */
static void test_sensors_co2_stable(void)
{
    fake_bus_reset();
    am_sensors_t s;
    am_sensors_init(&s, NULL);
    g_fake.co2_ppm = 750.f;
    g_fake.temp_c = 23.f;
    run_sensors(&s, 0, 400);
    float dp, dc;
    CHECK(am_sensors_co2_stable(&s, 400, &dp, &dc));
    CHECK(fabsf(dp) < 0.5f && fabsf(dc) < 0.05f);

    /* 拿到室外：壳内空气慢慢换完（每分钟约降 20 ppm，接近实测），温度往 17 °C 降 */
    uint32_t t = 401;
    for (; t <= 700; t++) {
        g_fake.co2_ppm = 430.f + (750.f - 430.f) * expf(-(float)(t - 400) / 900.f);
        g_fake.temp_c = 17.f + 6.f * expf(-(float)(t - 400) / 300.f);
        run_sensors(&s, t, t);
    }
    CHECK(am_sensors_co2_run_s(&s, 700) >= AM_FRC_WARMUP_S);
    CHECK(!am_sensors_co2_stable(&s, 700, &dp, &dc));
    CHECK(dp < -AM_FRC_STABLE_PPM);
    am_sensors_request_frc(&s, 430);
    run_sensors(&s, 701, 701);
    const am_frc_t *f = am_sensors_frc(&s);
    CHECK(f->state == AM_FRC_UNSTABLE && g_fake.scd_frc_count == 0 && g_fake.scd_periodic);

    /* 只有温度在变也不行 */
    g_fake.co2_ppm = 430.f;
    for (t = 702; t <= 1000; t++) {
        g_fake.temp_c = 23.f - (float)(t - 702) * 0.01f;
        run_sensors(&s, t, t);
    }
    CHECK(!am_sensors_co2_stable(&s, 1000, &dp, &dc));
    CHECK(fabsf(dp) < 0.5f && dc < -AM_FRC_STABLE_C);

    /* 读数稳住（带 ±8 ppm 的噪声）：3 分钟后放行 */
    g_fake.temp_c = 17.f;
    for (t = 1001; t <= 1170; t++) {
        g_fake.co2_ppm = 430.f + ((t / 5) % 2 ? 8.f : -8.f);
        run_sensors(&s, t, t);
    }
    CHECK(!am_sensors_co2_stable(&s, 1170, NULL, NULL)); /* 窗口头部还有变温时的帧 */
    for (; t <= 1300; t++) {
        g_fake.co2_ppm = 430.f + ((t / 5) % 2 ? 8.f : -8.f);
        run_sensors(&s, t, t);
    }
    CHECK(am_sensors_co2_stable(&s, 1300, &dp, &dc));
    am_sensors_request_frc(&s, 430);
    run_sensors(&s, 1301, 1301);
    CHECK(f->state == AM_FRC_OK && g_fake.scd_frc_count == 1);
    CHECK(!am_sensors_co2_stable(&s, 1301, NULL, NULL)); /* 重新开始测量，判据从头算 */
    g_fake.co2_ppm = 430.f;
    run_sensors(&s, 1302, 1320);
    CHECK_NEAR(value(&s, 1320, AM_M_CO2), 430.f, 9.f);

    /* 读数断档（传感器掉线）不算稳定 */
    run_sensors(&s, 1321, 1600);
    CHECK(am_sensors_co2_stable(&s, 1600, NULL, NULL));
    g_fake.present[FAKE_SCD41] = false;
    run_sensors(&s, 1601, 1630);
    CHECK(!am_sensors_co2_stable(&s, 1630, NULL, NULL));
}

/* ───────── 历史 ───────── */
static am_values_t mk_values(float pm25, float co2, bool co2_ok)
{
    am_values_t v = {0};
    v.v[AM_M_PM25] = pm25;
    v.v[AM_M_CO2] = co2;
    v.valid = AM_BIT(AM_M_PM25) | (co2_ok ? AM_BIT(AM_M_CO2) : 0);
    return v;
}

static void test_history_aggregate(void)
{
    am_record_t buf[8], out;
    am_history_t h;
    am_history_init(&h, buf, 8);
    int done = 0;
    for (uint32_t t = 600; t < 660; t++) {
        am_values_t v = mk_values(t < 620 ? 10.f : 20.f, (float)(t % 20), t % 2 == 0);
        if (am_history_feed(&h, t, false, &v, &out)) {
            done++;
            if (done == 1) {
                CHECK(out.ts == 600);
                CHECK_NEAR(out.v[AM_M_PM25], 10.f, 1e-5f);
                CHECK_NEAR(out.v[AM_M_CO2], 9.f, 1e-4f); /* 只对有效的偶数秒取平均：0,2,…,18 */
                CHECK(out.valid == (AM_BIT(AM_M_PM25) | AM_BIT(AM_M_CO2)));
                CHECK(out.flags == 0);
            }
        }
    }
    CHECK(done == 2);
    CHECK(am_history_count(&h) == 2);
    CHECK(am_history_at(&h, 1)->ts == 620);
    CHECK_NEAR(am_history_at(&h, 1)->v[AM_M_PM25], 20.f, 1e-5f);
    CHECK(am_history_at(&h, 2) == NULL);
    CHECK(am_history_latest_ts(&h) == 620);

    /* 整个时段没有任何有效数据：不产生记录 */
    am_values_t none = {0};
    for (uint32_t t = 660; t < 720; t++) {
        CHECK(!am_history_feed(&h, t, false, &none, NULL) || t == 660);
    }
    CHECK(am_history_count(&h) == 3); /* 660 那一下结算的是 640–659 这一段 */

    /* 采样中断数分钟后恢复：旧的那一段照常结算，时间戳不串 */
    am_values_t v = mk_values(5.f, 500.f, true);
    am_history_feed(&h, 1200, false, &v, NULL);
    CHECK(am_history_feed(&h, 1800, false, &v, &out));
    CHECK(out.ts == 1200);
}

static void test_history_ring_and_series(void)
{
    am_record_t buf[4];
    am_history_t h;
    am_history_init(&h, buf, 4);
    for (uint32_t i = 0; i < 6; i++) {
        am_record_t r = {0};
        r.ts = 6000 + i * 60;
        r.v[AM_M_CO2] = 100.f * (float)i;
        r.valid = AM_BIT(AM_M_CO2);
        am_history_push(&h, &r);
    }
    CHECK(am_history_count(&h) == 4);
    CHECK(am_history_at(&h, 0)->ts == 6120);
    CHECK(am_history_at(&h, 3)->ts == 6300);

    am_record_t out[8];
    CHECK(am_history_read_after(&h, 6180, out, 8) == 2);
    CHECK(out[0].ts == 6240 && out[1].ts == 6300);
    CHECK(am_history_read_after(&h, 0, out, 3) == 3);

    /* (6000, 6360] 分 6 段，每段 60 s；前两条已被环形区覆盖 → NaN */
    float s[6];
    CHECK(am_history_series(&h, AM_M_CO2, 6360, 360, s, 6) == 4);
    CHECK(isnan(s[0]) && isnan(s[1]));
    CHECK_NEAR(s[2], 200.f, 1e-3f);
    CHECK_NEAR(s[5], 500.f, 1e-3f);
    /* 分 3 段：每段两条取均值 */
    CHECK(am_history_series(&h, AM_M_CO2, 6360, 360, s, 3) == 2);
    CHECK(isnan(s[0]));
    CHECK_NEAR(s[1], 250.f, 1e-3f);
    CHECK_NEAR(s[2], 450.f, 1e-3f);
    /* 没有这个量的数据 */
    CHECK(am_history_series(&h, AM_M_PM25, 6360, 360, s, 6) == 0);

    /* 逐条统计：段均值会把尖峰摊平（上面最后一段是 450），这里必须给出真正的最高值 */
    am_stats_t st;
    am_history_stats(&h, AM_M_CO2, 6360, 360, &st);
    CHECK(st.n == 4);
    CHECK_NEAR(st.min, 200.f, 1e-3f);
    CHECK_NEAR(st.max, 500.f, 1e-3f);
    CHECK_NEAR(st.avg, 350.f, 1e-3f);
    am_history_stats(&h, AM_M_CO2, 6300, 120, &st); /* 右端不含 6300 这一条，与曲线的分段一致 */
    CHECK(st.n == 2 && st.max == 400.f);
    am_history_stats(&h, AM_M_PM25, 6360, 360, &st);
    CHECK(st.n == 0);

    /* 画图用的分级线与分级函数一致 */
    for (int m = 0; m < AM_M_COUNT; m++) {
        float b[3], lo, hi;
        CHECK(am_level_bounds((am_metric_t)m, b) != am_level_comfort((am_metric_t)m, &lo, &hi));
        if (am_level_bounds((am_metric_t)m, b)) {
            for (int i = 0; i < 3; i++) {
                CHECK(am_level_of((am_metric_t)m, b[i]) == (am_level_t)(AM_LVL_FAIR + i));
                CHECK(am_level_of((am_metric_t)m, b[i] - 0.01f) == (am_level_t)(AM_LVL_GOOD + i));
            }
        } else {
            CHECK(am_level_of((am_metric_t)m, lo) == AM_LVL_GOOD && am_level_of((am_metric_t)m, hi) == AM_LVL_GOOD);
            CHECK(am_level_of((am_metric_t)m, lo - 0.1f) != AM_LVL_GOOD && am_level_of((am_metric_t)m, hi + 0.1f) != AM_LVL_GOOD);
        }
    }
}

static void test_history_time_fix(void)
{
    am_record_t buf[8], out[8];
    am_history_t h;
    am_history_init(&h, buf, 8);
    am_values_t v = mk_values(7.f, 700.f, true);
    for (uint32_t t = 1000; t < 1070; t++) {
        am_history_feed(&h, t, true, &v, NULL);
    }
    CHECK(am_history_count(&h) == 3); /* 1000、1020、1040 */
    CHECK(am_history_at(&h, 0)->flags & AM_REC_TIME_EST);
    CHECK(am_history_read_after(&h, 0, out, 8) == 0); /* 估计时间的记录不外发 */
    CHECK(am_history_latest_ts(&h) == 0);

    CHECK(am_history_fix_time(&h, 1000000 + 17, AM_REC_UNSAVED) == 3);
    CHECK(am_history_at(&h, 0)->ts == 1001000); /* 1000 + 1000017 = 1001017 → 对齐到 20 s 边界 */
    CHECK(am_history_at(&h, 2)->ts == 1001040);
    CHECK(!(am_history_at(&h, 0)->flags & AM_REC_TIME_EST));
    CHECK(am_history_read_after(&h, 0, out, 8) == 3);
    CHECK(am_history_latest_ts(&h) == 1001040);

    CHECK(am_history_take_flagged(&h, AM_REC_UNSAVED, out, 2) == 2);
    CHECK(out[0].ts == 1001000 && out[1].ts == 1001020);
    CHECK(am_history_take_flagged(&h, AM_REC_UNSAVED, out, 8) == 1);
    CHECK(am_history_take_flagged(&h, AM_REC_UNSAVED, out, 8) == 0);
    CHECK(am_history_fix_time(&h, 5, 0) == 0); /* 再次对时不重复平移 */
}

/* ───────── 存储 ───────── */
static void day_file(const char *root, uint32_t ts, char *file, size_t fcap, char *dir, size_t dcap)
{
    int y, mo, d;
    am_civil_from_ts(ts, &y, &mo, &d, NULL, NULL, NULL);
    snprintf(dir, dcap, "%s/%04d", root, y);
    snprintf(file, fcap, "%s/%04d/%04d%02d%02d.csv", root, y, y, mo, d);
}

static void cleanup_day(const char *root, uint32_t ts)
{
    char file[200], dir[200];
    day_file(root, ts, file, sizeof(file), dir, sizeof(dir));
    remove(file);
    rm_dir(dir);
}

static am_record_t mk_record(uint32_t ts, float pm25, float co2)
{
    am_record_t r = {0};
    r.ts = ts;
    r.v[AM_M_PM25] = pm25;
    r.v[AM_M_CO2] = co2;
    r.valid = AM_BIT(AM_M_PM25) | AM_BIT(AM_M_CO2);
    return r;
}

static void test_csv(void)
{
    am_record_t r = {0}, back;
    r.ts = 1795000020u;
    for (int m = 0; m < AM_M_COUNT; m++) {
        r.v[m] = 1.25f + (float)m * 10.f;
    }
    r.valid = (uint16_t)(AM_BIT(AM_M_COUNT) - 1) & (uint16_t)~AM_BIT(AM_M_PM4);
    r.flags = AM_REC_UNSAVED;
    char line[192];
    int len = am_csv_format(&r, line, sizeof(line));
    CHECK(len > 0 && line[len - 1] == '\n');
    CHECK(strncmp(line, "1795000020,2026-11-18T", 22) == 0);
    CHECK(am_csv_parse(line, &back));
    CHECK(back.ts == r.ts && back.valid == r.valid && back.flags == 0);
    for (int m = 0; m < AM_M_COUNT; m++) {
        if (r.valid & AM_BIT(m)) {
            CHECK_NEAR(back.v[m], r.v[m], 0.051f);
        }
    }
    CHECK(am_csv_format(&r, line, 20) == -1);

    CHECK(!am_csv_parse("ts,utc,pm1,pm25,pm4,pm10,co2,t,rh,voc,nox\n", &back));
    CHECK(!am_csv_parse("\n", &back));
    CHECK(!am_csv_parse("1795000020,2026-11-18T03:07:00Z,1.0,2.0,3.", &back)); /* 掉电截断 */
    CHECK(!am_csv_parse("1795000020,2026-11-18T03:07:00Z,,,,,,,,,\n", &back));  /* 全空 */
    CHECK(am_csv_parse("1795000020,2026-11-18T03:07:00Z,,,,,612,,,,\r\n", &back));
    CHECK(back.valid == AM_BIT(AM_M_CO2));
    CHECK_NEAR(back.v[AM_M_CO2], 612.f, 1e-3f);
}

static void test_store(void)
{
    char root[160];
    snprintf(root, sizeof(root), "%s/store", g_tmp);
    am_store_t st;
    CHECK(am_store_init(&st, root) == 0);

    /* 跨年：2026-12-31 23:58 起 4 条 */
    const uint32_t t0 = 1798761480u;
    int y, mo, d, h, mi;
    am_civil_from_ts(t0, &y, &mo, &d, &h, &mi, NULL);
    CHECK(y == 2026 && mo == 12 && d == 31 && h == 23 && mi == 58);
    for (int i = 0; i < 4; i++) {
        am_record_t r = mk_record(t0 + (uint32_t)i * 60u, 10.f + (float)i, 600.f + (float)i);
        CHECK(am_store_append(&st, &r) == 0);
    }
    char file[200], dir[200];
    day_file(root, t0 + 180, file, sizeof(file), dir, sizeof(dir));
    CHECK(strstr(file, "/2027/20270101.csv") != NULL);
    FILE *f = fopen(file, "rb");
    CHECK(f != NULL);
    if (f) {
        char line[192];
        CHECK(fgets(line, sizeof(line), f) && strncmp(line, "ts,utc,pm1", 10) == 0);
        fclose(f);
        /* 模拟掉电：文件尾留下半行 */
        f = fopen(file, "ab");
        fputs("1798761720,2027-01-01T00:02:00Z,1.0,2.", f);
        fclose(f);
    }

    const uint32_t now = t0 + 600;
    am_record_t out[8];
    CHECK(am_store_read_after(&st, 0, now, out, 8) == 4);
    for (int i = 0; i < 4; i++) {
        CHECK(out[i].ts == t0 + (uint32_t)i * 60u);
        CHECK_NEAR(out[i].v[AM_M_CO2], 600.f + (float)i, 0.06f);
    }
    CHECK(am_store_read_after(&st, t0 + 60, now, out, 8) == 2);
    CHECK(out[0].ts == t0 + 120);
    CHECK(am_store_read_after(&st, 0, now, out, 3) == 3);
    CHECK(am_store_read_after(&st, t0 + 180, now, out, 8) == 0);
    /* 超过回溯天数的旧数据不再读出 */
    CHECK(am_store_read_after(&st, 0, now + (AM_STORE_BACKLOG_DAYS + 2) * 86400u, out, 8) == 0);

    cleanup_day(root, t0);
    cleanup_day(root, t0 + 180);
    CHECK(rm_dir(root) == 0); /* 目录里不应留下别的文件 */
}

/* ───────── 上传 ───────── */
typedef struct {
    am_record_t recs[200];
    int n;
    int status;
    int posts;
    int saves;
    uint32_t saved_cursor;
    size_t last_len;
    char last_body[512];
} fake_srv_t;

static int srv_fetch(void *ctx, uint32_t after_ts, am_record_t *out, int max)
{
    fake_srv_t *s = ctx;
    int n = 0;
    for (int i = 0; i < s->n && n < max; i++) {
        if (s->recs[i].ts > after_ts) {
            out[n++] = s->recs[i];
        }
    }
    return n;
}

static int srv_post(void *ctx, const char *body, size_t len)
{
    fake_srv_t *s = ctx;
    s->posts++;
    s->last_len = len;
    snprintf(s->last_body, sizeof(s->last_body), "%s", body);
    return s->status;
}

static void srv_save(void *ctx, uint32_t cursor)
{
    fake_srv_t *s = ctx;
    s->saves++;
    s->saved_cursor = cursor;
}

static void test_upload_json(void)
{
    am_record_t r = {0};
    r.ts = 1767225600u;
    r.v[AM_M_PM25] = 5.1f;
    r.v[AM_M_CO2] = 612.f;
    r.v[AM_M_VOC] = NAN; /* 标了有效但其实是 NaN：必须输出 null，不能产生非法 JSON */
    r.valid = AM_BIT(AM_M_PM25) | AM_BIT(AM_M_CO2) | AM_BIT(AM_M_VOC);
    const char *want = "{\"device\":\"am-test\",\"fw\":\"0.1.0\",\"period\":20,\"records\":[{\"ts\":1767225600,\"pm1\":null,"
                       "\"pm25\":5.10,\"pm4\":null,\"pm10\":null,\"co2\":612.0,\"t\":null,\"rh\":null,"
                       "\"voc\":null,\"nox\":null}]}";
    char buf[512];
    int len = am_upload_build_json(buf, sizeof(buf), "am-test", "0.1.0", &r, 1);
    CHECK(len == (int)strlen(want));
    CHECK(strcmp(buf, want) == 0);
    /* 缓冲区刚好够 / 差一个字节 */
    CHECK(am_upload_build_json(buf, (size_t)len + 1, "am-test", "0.1.0", &r, 1) == len);
    memset(buf, 0x55, sizeof(buf));
    CHECK(am_upload_build_json(buf, (size_t)len, "am-test", "0.1.0", &r, 1) == -1);
    CHECK((unsigned char)buf[len] == 0x55); /* 没有写出界 */
    len = am_upload_build_json(buf, sizeof(buf), "d", "f", &r, 0);
    CHECK(len > 0 && strcmp(buf, "{\"device\":\"d\",\"fw\":\"f\",\"period\":20,\"records\":[]}") == 0);
}

static void test_upload_step(void)
{
    static fake_srv_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.n = 150;
    for (int i = 0; i < srv.n; i++) {
        srv.recs[i] = mk_record(1000000u + (uint32_t)i * 60u, 1.f, 500.f);
    }
    am_upload_io_t io = {&srv, srv_fetch, srv_post, srv_save};
    am_uploader_t u;
    am_uploader_init(&u, &io, "am-test", "0.1.0", 0);

    /* 服务器不可达：不丢数据，按 30 s 起翻倍退避，上限 1800 s */
    srv.status = -1;
    uint32_t now = 5000;
    CHECK(am_uploader_step(&u, now, 4) == -1);
    CHECK(u.cursor_ts == 0 && u.fail_streak == 1 && u.retry_at == now + 30);
    CHECK(srv.posts == 1);
    CHECK(am_uploader_step(&u, now + 29, 4) == 0);
    CHECK(srv.posts == 1); /* 退避期内不发请求 */
    const uint32_t want[] = {60, 120, 240, 480, 960, 1800, 1800};
    for (int i = 0; i < 7; i++) {
        now = u.retry_at;
        srv.status = 503;
        CHECK(am_uploader_step(&u, now, 4) == -1);
        CHECK(u.retry_at - now == want[i]);
    }
    CHECK(u.cursor_ts == 0 && srv.saves == 0 && u.last_status == 503);

    /* 恢复：一次最多 2 批 */
    now = u.retry_at;
    srv.status = 200;
    CHECK(am_uploader_step(&u, now, 2) == 120);
    CHECK(u.cursor_ts == srv.recs[119].ts && srv.saved_cursor == u.cursor_ts && srv.saves == 2);
    CHECK(u.fail_streak == 0 && u.retry_at == 0 && u.last_ok_time == now);
    CHECK(am_uploader_step(&u, now + 1, 2) == 30);
    CHECK(u.cursor_ts == srv.recs[149].ts && u.sent_total == 150);
    int posts = srv.posts;
    CHECK(am_uploader_step(&u, now + 2, 2) == 0);
    CHECK(srv.posts == posts); /* 没有新数据就不发请求 */

    /* 第一批成功、第二批失败：游标停在第一批末尾 */
    memset(&srv, 0, sizeof(srv));
    srv.n = 100;
    for (int i = 0; i < srv.n; i++) {
        srv.recs[i] = mk_record(2000000u + (uint32_t)i * 60u, 1.f, 500.f);
    }
    am_uploader_init(&u, &io, "am-test", "0.1.0", 0);
    srv.status = 204;
    CHECK(am_uploader_step(&u, 100, 1) == 60);
    srv.status = 401;
    CHECK(am_uploader_step(&u, 101, 1) == -1);
    CHECK(u.cursor_ts == srv.recs[59].ts);
    /* 单批 60 条满记录的 JSON 不会超出内部缓冲区 */
    for (int i = 0; i < srv.n; i++) {
        for (int m = 0; m < AM_M_COUNT; m++) {
            srv.recs[i].v[m] = 99999.94f;
        }
        srv.recs[i].ts = 4000000000u + (uint32_t)i * 60u;
        srv.recs[i].valid = (uint16_t)(AM_BIT(AM_M_COUNT) - 1);
    }
    am_uploader_init(&u, &io, "am-0123456789ab", "0.1.0", 0);
    srv.status = 200;
    CHECK(am_uploader_step(&u, 200, 1) == 60);
}

/* ───────── 整条链路 ───────── */
static uint32_t g_saved_time;
static int g_saved_calls;

static void save_time_cb(void *ctx, uint32_t epoch)
{
    (void)ctx;
    g_saved_time = epoch;
    g_saved_calls++;
}

static void run_app(am_app_t *a, int seconds)
{
    for (int i = 0; i < seconds; i++) {
        am_app_tick(a);
        g_ms += 1000;
    }
}

static void test_app_pipeline(void)
{
    char root[160];
    snprintf(root, sizeof(root), "%s/app", g_tmp);
    const uint32_t E = 1795000000u; /* 对时得到的真实时间，故意不落在整分钟上（:40） */
    static am_record_t ring[4320], out[64];
    static am_app_t app;
    am_app_port_t port = {NULL, NULL, NULL, save_time_cb};

    fake_bus_reset();
    g_ms = 0;
    g_saved_time = 0;
    g_saved_calls = 0;
    am_clock_init(uptime_ms);
    am_clock_set(AM_EPOCH_FALLBACK, false);
    am_app_init(&app, &port, ring, 4320, NULL);
    CHECK(am_app_attach_store(&app, root) == 0);

    /* 未对时：照常采集聚合，但不写卡、不外发 */
    run_app(&app, 70);
    am_app_status_t st;
    am_app_get_status(&app, &st);
    CHECK(st.hist_count == 3 && !st.time_synced && st.store_ok);
    CHECK(st.store_written == 0 && g_saved_calls == 0);
    CHECK((st.values.valid & AM_BIT(AM_M_CO2)) && (st.values.valid & AM_BIT(AM_M_PM25)));
    CHECK(st.sensor[AM_SENSOR_SGP41].state == AM_SS_OK);
    CHECK(am_app_fetch_after(&app, 0, out, 64) == 0);
    CHECK(am_app_latest_ts(&app) == 0);
    float s[180];
    CHECK(am_app_series(&app, AM_M_CO2, 3600, s, 180) == 3); /* 界面上的曲线不受影响 */

    /* 对时：三条记录平移到真实时间并补写到卡里 */
    am_app_time_synced(&app, E);
    run_app(&app, 1);
    am_app_get_status(&app, &st);
    CHECK(st.time_synced && st.store_written == 3 && st.store_errors == 0);
    CHECK(g_saved_calls == 1 && g_saved_time == E);
    CHECK(am_app_fetch_after(&app, 0, out, 64) == 3);
    CHECK(out[0].ts == (E - 70) / 20 * 20 && out[1].ts == out[0].ts + 20 && out[2].ts == out[0].ts + 40);
    CHECK_NEAR(out[2].v[AM_M_CO2], 600.f, 0.5f);
    CHECK(am_app_series(&app, AM_M_CO2, 3600, s, 180) == 3);

    /* 之后每满 20 s 写一条，文件内保持升序；时间仍是每分钟存一次 */
    run_app(&app, 100);
    am_app_get_status(&app, &st);
    CHECK(st.hist_count == 8 && st.store_written == 8);
    CHECK(g_saved_calls == 3);
    int n = am_app_fetch_after(&app, 0, out, 64);
    CHECK(n == 8);
    for (int i = 1; i < n; i++) {
        CHECK(out[i].ts > out[i - 1].ts);
    }
    CHECK(am_app_latest_ts(&app) == out[n - 1].ts);
    CHECK(am_app_fetch_after(&app, out[5].ts, out, 64) == 2);

    /* 界面发来的请求在采集线程里执行 */
    run_app(&app, 120);
    am_app_request_co2_calibration(&app, 430);
    am_app_get_status(&app, &st);
    CHECK(st.co2_frc.state == AM_FRC_PENDING && st.co2_run_s >= AM_FRC_WARMUP_S);
    run_app(&app, 1);
    am_app_get_status(&app, &st);
    CHECK(st.co2_frc.state == AM_FRC_OK && st.co2_frc.seq == 1 && g_fake.scd_frc_target == 430);
    am_app_request_fan_clean(&app);
    am_app_set_calibration(&app, -2.f, 0);
    run_app(&app, 2);
    am_app_get_status(&app, &st);
    CHECK(g_fake.sps_fan_clean_count == 1 && st.fan_cleaning);
    CHECK_NEAR(st.values.v[AM_M_TEMP], 23.f, 0.01f);

    /* 断电重启：没有 RTC，用上次保存的时间估计；最近 24 小时的记录从卡里恢复 */
    static am_app_t app2;
    static am_record_t ring2[4320];
    uint32_t last_saved = g_saved_time;
    fake_bus_reset();
    g_ms = 0;
    am_clock_init(uptime_ms);
    am_clock_set(last_saved, false);
    am_app_init(&app2, &port, ring2, 4320, NULL);
    CHECK(am_app_attach_store(&app2, root) == 14);
    am_app_get_status(&app2, &st);
    CHECK(st.hist_count == 14);
    CHECK(am_app_series(&app2, AM_M_CO2, 3600, s, 180) == 14);
    CHECK(am_app_series(&app2, AM_M_PM25, 3600, s, 180) == 13); /* 开机头 30 s 的 PM 读数不采用，第一条记录里没有 */
    /* 重启后停电 2 小时才对上时：新记录接在旧记录后面，不重不乱 */
    run_app(&app2, 130);
    am_app_time_synced(&app2, last_saved + 7200);
    run_app(&app2, 2);
    n = am_app_fetch_after(&app2, 0, out, 64);
    CHECK(n == 20);
    for (int i = 1; i < n; i++) {
        CHECK(out[i].ts > out[i - 1].ts);
    }
    CHECK(out[n - 1].ts >= last_saved + 7200 - 130);

    /* 没有存储卡：上传从内存取数 */
    static am_app_t app3;
    static am_record_t ring3[16];
    fake_bus_reset();
    g_ms = 0;
    am_clock_init(uptime_ms);
    am_clock_set(E, true);
    am_app_init(&app3, NULL, ring3, 16, NULL);
    run_app(&app3, 150);
    am_app_get_status(&app3, &st);
    CHECK(!st.store_ok && st.store_written == 0);
    CHECK(am_app_fetch_after(&app3, 0, out, 64) == 7); /* 150 s 里结算完 7 段，第 8 段还在累加 */

    for (uint32_t t = E - 86400u; t <= E + 3 * 86400u; t += 86400u) {
        cleanup_day(root, t);
    }
    CHECK(rm_dir(root) == 0);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        g_tmp = argv[1];
    }
    if (argc > 2) {
        g_fw_bin = argv[2];
    }
    RUN(test_level);
    RUN(test_clock);
    RUN(test_settings);
    RUN(test_fw_image);
    RUN(test_fw_version_url);
    RUN(test_sensors_happy);
    RUN(test_sensors_default_compensation);
    RUN(test_sensors_absent_then_plugged);
    RUN(test_sps30_out_of_range);
    RUN(test_sps30_silent_reset);
    RUN(test_sps30_jump_hold);
    RUN(test_sps30_fan_fault);
    RUN(test_bus_stuck_recovery);
    RUN(test_bus_shorted);
    RUN(test_bus_single_sensor_loss);
    RUN(test_sensors_dropout_recovery);
    RUN(test_sensors_crc_error);
    RUN(test_sgp41_conditioning_limit);
    RUN(test_sensors_warm_restart);
    RUN(test_sensors_sht_alt_addr);
    RUN(test_sensors_fan_clean_and_altitude);
    RUN(test_sensors_co2_frc);
    RUN(test_sensors_asc_off);
    RUN(test_sensors_co2_stable);
    RUN(test_history_aggregate);
    RUN(test_history_ring_and_series);
    RUN(test_history_time_fix);
    RUN(test_csv);
    RUN(test_store);
    RUN(test_upload_json);
    RUN(test_upload_step);
    RUN(test_app_pipeline);
    RUN(test_display_swap);
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
