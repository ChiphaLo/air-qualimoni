#include "fake_bus.h"

#include <string.h>

#include "sensirion_i2c_hal.h"

fake_bus_t g_fake;

#define ADDR_SPS30 0x69
#define ADDR_SCD41 0x62
#define ADDR_SGP41 0x59

/* 每个器件最近收到的命令，下一次读事务据此作答 */
typedef struct {
    uint16_t cmd;
    bool has_cmd;
} pending_t;

static pending_t s_pending[FAKE_DEV_COUNT];
static uint16_t s_frc_resp; /* SCD41 最近一次 FRC 的应答字 */

void fake_bus_reset(void)
{
    memset(&g_fake, 0, sizeof(g_fake));
    memset(s_pending, 0, sizeof(s_pending));
    for (int i = 0; i < FAKE_DEV_COUNT; i++) {
        g_fake.present[i] = true;
    }
    g_fake.sht_addr = 0x44;
    g_fake.pm1 = 5.f;
    g_fake.pm25 = 8.f;
    g_fake.pm4 = 9.f;
    g_fake.pm10 = 10.f;
    g_fake.co2_ppm = 600.f;
    g_fake.temp_c = 25.f;
    g_fake.rh = 50.f;
    g_fake.sraw_voc = 30000;
    g_fake.sraw_nox = 16000;
    g_fake.scd_period = 5;
    g_fake.scd_asc = g_fake.scd_asc_saved = 1;
}

bool fake_bus_recover(void)
{
    g_fake.bus_recover_count++;
    g_fake.bus_low = false;
    return !g_fake.bus_shorted;
}

static uint8_t crc8(const uint8_t *d, int n)
{
    uint8_t crc = 0xFF;
    for (int i = 0; i < n; i++) {
        crc ^= d[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static int dev_of(uint8_t addr)
{
    if (addr == ADDR_SPS30) {
        return FAKE_SPS30;
    }
    if (addr == ADDR_SCD41) {
        return FAKE_SCD41;
    }
    if (addr == ADDR_SGP41) {
        return FAKE_SGP41;
    }
    if (addr == g_fake.sht_addr) {
        return FAKE_SHT40;
    }
    return -1;
}

static uint16_t clamp_u16(float v)
{
    return v < 0.f ? 0 : (v > 65535.f ? 65535 : (uint16_t)(v + 0.5f));
}

/* 把若干 16 位字按“高字节、低字节、CRC”的格式写入应答 */
static int put_words(uint8_t *out, const uint16_t *w, int n, bool bad_crc)
{
    for (int i = 0; i < n; i++) {
        out[i * 3] = (uint8_t)(w[i] >> 8);
        out[i * 3 + 1] = (uint8_t)w[i];
        out[i * 3 + 2] = crc8(&out[i * 3], 2);
        if (bad_crc) {
            out[i * 3 + 2] ^= 0x5A;
        }
    }
    return n * 3;
}

static void float_words(float f, uint16_t *w)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    w[0] = (uint16_t)(u >> 16);
    w[1] = (uint16_t)u;
}

/* 校验写入的参数字（2 字节 + CRC），返回是否正确 */
static bool arg_word(const uint8_t *p, uint16_t *out)
{
    if (crc8(p, 2) != p[2]) {
        return false;
    }
    *out = (uint16_t)((p[0] << 8) | p[1]);
    return true;
}

/* ── 写事务 ── */
static int8_t write_sht40(const uint8_t *d, uint8_t n)
{
    if (n != 1) {
        return -1;
    }
    s_pending[FAKE_SHT40].cmd = d[0];
    s_pending[FAKE_SHT40].has_cmd = true;
    return 0;
}

static int8_t write_sgp41(uint16_t cmd, const uint8_t *arg, uint8_t n)
{
    if (cmd == 0x2612 || cmd == 0x2619) {
        uint16_t rh, t;
        if (n != 6 || !arg_word(arg, &rh) || !arg_word(arg + 3, &t)) {
            return -1;
        }
        g_fake.sgp_last_rh_ticks = rh;
        g_fake.sgp_last_t_ticks = t;
        if (cmd == 0x2612) {
            g_fake.sgp_cond_count++;
        } else {
            g_fake.sgp_raw_count++;
        }
    } else if (cmd != 0x3682 && cmd != 0x3615 && cmd != 0x280E) {
        return -1;
    }
    return 0;
}

static int8_t write_scd41(uint16_t cmd, const uint8_t *arg, uint8_t n)
{
    if (cmd == 0x36f6) {
        return -1; /* wake_up：按手册，传感器不应答这条命令 */
    }
    if (g_fake.scd_periodic && cmd != 0xec05 && cmd != 0xe4b8 && cmd != 0x3f86) {
        return -1; /* 周期测量期间只接受读数、查询就绪和停止 */
    }
    switch (cmd) {
    case 0x3f86:
        g_fake.scd_periodic = false;
        break;
    case 0x21b1:
        g_fake.scd_periodic = true;
        g_fake.scd_polls = 0;
        g_fake.scd_start_count++;
        break;
    case 0x2427:
        if (n != 3 || !arg_word(arg, &g_fake.scd_altitude)) {
            return -1;
        }
        break;
    case 0x3646: /* reinit：重新载入掉电保持的设置 */
        g_fake.scd_altitude = 0;
        g_fake.scd_asc = g_fake.scd_asc_saved;
        break;
    case 0x2416:
        if (n != 3 || !arg_word(arg, &g_fake.scd_asc)) {
            return -1;
        }
        break;
    case 0x3615:
        g_fake.scd_asc_saved = g_fake.scd_asc;
        g_fake.scd_persist_altitude = g_fake.scd_altitude;
        g_fake.scd_persist_count++;
        break;
    case 0x2313:
        break;
    case 0x362f: { /* 强制校准：修正量 = 目标 − 当前读数；从没测量过时返回 0xFFFF */
        uint16_t target;
        if (n != 3 || !arg_word(arg, &target)) {
            return -1;
        }
        g_fake.scd_frc_count++;
        g_fake.scd_frc_target = target;
        if (g_fake.scd_start_count == 0 || g_fake.scd_frc_fail) {
            s_frc_resp = 0xFFFF;
        } else {
            float corr = (float)target - (g_fake.co2_ppm + g_fake.scd_frc_offset);
            int c = (int)(corr < 0 ? corr - 0.5f : corr + 0.5f);
            g_fake.scd_frc_offset += (float)c;
            s_frc_resp = (uint16_t)(0x8000 + c);
        }
        break;
    }
    case 0x3682:
    case 0xec05:
    case 0xe4b8:
        break;
    default:
        return -1;
    }
    return 0;
}

static int8_t write_sps30(uint16_t cmd, const uint8_t *arg, uint8_t n)
{
    switch (cmd) {
    case 0x0010: {
        uint16_t fmt;
        if (n != 3 || !arg_word(arg, &fmt) || fmt != 0x0300 || g_fake.sps_measuring) {
            return -1; /* 已在测量时再次启动会被拒绝 */
        }
        g_fake.sps_measuring = true;
        g_fake.sps_start_count++;
        break;
    }
    case 0x0104:
        g_fake.sps_measuring = false;
        break;
    case 0x5607:
        if (!g_fake.sps_measuring) {
            return -1;
        }
        g_fake.sps_fan_clean_count++;
        break;
    case 0x0202:
        break; /* 手册没有限定模式：空闲时也应答，只是一直报告"没有新数据" */
    case 0x0300:
        if (!g_fake.sps_measuring) {
            return -1;
        }
        break;
    case 0xd210:
        g_fake.sps_clear_count++;
        break;
    case 0xd100:
    case 0xd206:
        break;
    default:
        return -1;
    }
    return 0;
}

int8_t sensirion_i2c_hal_write(uint8_t address, const uint8_t *data, uint8_t count)
{
    g_fake.tx_count++;
    int dev = dev_of(address);
    if (g_fake.bus_low || g_fake.bus_shorted || dev < 0 || !g_fake.present[dev] || count == 0) {
        return -1;
    }
    if (dev == FAKE_SHT40) {
        return write_sht40(data, count);
    }
    if (count < 2) {
        return -1;
    }
    uint16_t cmd = (uint16_t)((data[0] << 8) | data[1]);
    int8_t rc;
    if (dev == FAKE_SGP41) {
        rc = write_sgp41(cmd, data + 2, (uint8_t)(count - 2));
    } else if (dev == FAKE_SCD41) {
        rc = write_scd41(cmd, data + 2, (uint8_t)(count - 2));
    } else {
        rc = write_sps30(cmd, data + 2, (uint8_t)(count - 2));
    }
    if (rc == 0) {
        s_pending[dev].cmd = cmd;
        s_pending[dev].has_cmd = true;
    }
    return rc;
}

/* ── 读事务 ── */
int8_t sensirion_i2c_hal_read(uint8_t address, uint8_t *data, uint8_t count)
{
    g_fake.tx_count++;
    int dev = dev_of(address);
    if (g_fake.bus_low || g_fake.bus_shorted || dev < 0 || !g_fake.present[dev] || !s_pending[dev].has_cmd) {
        return -1;
    }
    uint16_t cmd = s_pending[dev].cmd;
    s_pending[dev].has_cmd = false;
    bool bad = g_fake.bad_crc[dev];
    uint8_t resp[64];
    uint16_t w[20];
    int len = 0;

    switch (dev) {
    case FAKE_SHT40:
        if (cmd == 0x89) {
            w[0] = 0x1234;
            w[1] = 0x5678;
        } else if (cmd == 0xfd) {
            w[0] = clamp_u16((g_fake.temp_c + 45.f) * 65535.f / 175.f);
            w[1] = clamp_u16((g_fake.rh + 6.f) * 65535.f / 125.f);
        } else {
            return -1;
        }
        len = put_words(resp, w, 2, bad);
        break;
    case FAKE_SGP41:
        if (cmd == 0x3682) {
            w[0] = 0x0000;
            w[1] = 0x0401;
            w[2] = 0xBEEF;
            len = put_words(resp, w, 3, bad);
        } else if (cmd == 0x2612) {
            w[0] = g_fake.sraw_voc;
            len = put_words(resp, w, 1, bad);
        } else if (cmd == 0x2619) {
            w[0] = g_fake.sraw_voc;
            w[1] = g_fake.sraw_nox;
            len = put_words(resp, w, 2, bad);
        } else {
            return -1;
        }
        break;
    case FAKE_SCD41:
        if (cmd == 0x3682) {
            w[0] = 0xF896;
            w[1] = 0x31F7;
            w[2] = 0x3B0A;
            len = put_words(resp, w, 3, bad);
        } else if (cmd == 0xe4b8) {
            if (g_fake.scd_periodic && g_fake.scd_polls < 255) {
                g_fake.scd_polls++;
            }
            w[0] = (g_fake.scd_periodic && g_fake.scd_polls >= g_fake.scd_period) ? 0x8006 : 0x8000;
            len = put_words(resp, w, 1, bad);
        } else if (cmd == 0xec05) {
            if (!g_fake.scd_periodic || g_fake.scd_polls < g_fake.scd_period) {
                return -1; /* 没有新数据时读数会被 NACK */
            }
            g_fake.scd_polls = 0;
            w[0] = clamp_u16(g_fake.co2_ppm + g_fake.scd_frc_offset);
            w[1] = clamp_u16((g_fake.temp_c + 45.f) * 65535.f / 175.f);
            w[2] = clamp_u16(g_fake.rh * 65535.f / 100.f);
            len = put_words(resp, w, 3, bad);
        } else if (cmd == 0x362f) {
            w[0] = s_frc_resp;
            len = put_words(resp, w, 1, bad);
        } else if (cmd == 0x2313) {
            w[0] = g_fake.scd_asc;
            len = put_words(resp, w, 1, bad);
        } else {
            return -1;
        }
        break;
    case FAKE_SPS30:
        if (cmd == 0xd100) {
            w[0] = 0x0203; /* 固件 2.3 */
            len = put_words(resp, w, 1, bad);
        } else if (cmd == 0x0202) {
            w[0] = g_fake.sps_measuring ? 1 : 0;
            len = put_words(resp, w, 1, bad);
        } else if (cmd == 0xd206) {
            w[0] = (uint16_t)(g_fake.sps_status >> 16);
            w[1] = (uint16_t)g_fake.sps_status;
            len = put_words(resp, w, 2, bad);
        } else if (cmd == 0x0300) {
            const float f[10] = {g_fake.pm1,          g_fake.pm25,         g_fake.pm4,          g_fake.pm10,
                                 g_fake.pm1 * 7.f,    g_fake.pm1 * 8.f,    g_fake.pm25 * 5.2f,  g_fake.pm4 * 4.7f,
                                 g_fake.pm10 * 4.3f,  0.55f};
            for (int i = 0; i < 10; i++) {
                float_words(f[i], &w[i * 2]);
            }
            len = put_words(resp, w, 20, bad);
        } else {
            return -1;
        }
        break;
    default:
        return -1;
    }
    if (count > len) {
        return -1;
    }
    memcpy(data, resp, count);
    return 0;
}

void sensirion_i2c_hal_sleep_usec(uint32_t useconds)
{
    g_fake.slept_us += useconds;
}

void sensirion_i2c_hal_init(void)
{
}

void sensirion_i2c_hal_free(void)
{
}

int16_t sensirion_i2c_hal_select_bus(uint8_t bus_idx)
{
    return bus_idx == 0 ? 0 : -1;
}
