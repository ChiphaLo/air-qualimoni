/* 主机上的假 I2C 总线：按数据手册的命令格式（含 CRC-8）模拟 SPS30、SCD41、SHT40、SGP41，
 * 实现 sensirion_i2c_hal.h 的全部函数。主机测试与 PC 模拟器共用。 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { FAKE_SPS30 = 0, FAKE_SCD41, FAKE_SHT40, FAKE_SGP41, FAKE_DEV_COUNT } fake_dev_t;

typedef struct {
    /* 故障注入 */
    bool present[FAKE_DEV_COUNT]; /* false = 不应答 */
    bool bad_crc[FAKE_DEV_COUNT]; /* true = 回读数据的 CRC 出错 */
    uint8_t sht_addr;             /* 0x44、0x45 或 0x46 */
    bool bus_low;                 /* SDA 被某颗从机拉住：所有传输都失败，fake_bus_recover() 能放开 */
    bool bus_shorted;             /* 线被短接：所有传输都失败，恢复也没用 */

    /* 环境真值 */
    float pm1, pm25, pm4, pm10;
    float co2_ppm, temp_c, rh;
    uint16_t sraw_voc, sraw_nox;
    uint32_t sps_status;
    uint8_t scd_period;           /* 每轮询这么多次给出一帧新数据（真机为 5 s） */

    /* 器件内部状态与观测量 */
    bool sps_measuring;
    bool scd_periodic;
    uint8_t scd_polls;
    uint16_t scd_altitude;
    uint32_t sgp_cond_count;
    uint32_t sgp_raw_count;
    uint16_t sgp_last_rh_ticks, sgp_last_t_ticks;
    uint32_t sps_fan_clean_count;
    uint32_t sps_start_count;
    uint32_t sps_clear_count;
    uint32_t bus_recover_count;
    uint32_t scd_start_count;
    uint32_t scd_frc_count;
    uint16_t scd_frc_target;
    float scd_frc_offset;         /* 强制校准累计的修正量，加在 CO₂ 读数上 */
    bool scd_frc_fail;            /* 故障注入：FRC 返回 0xFFFF */
    uint16_t scd_asc, scd_asc_saved; /* 自动校准开关：RAM 里的、EEPROM 里的（出厂为开） */
    uint32_t scd_persist_count;
    uint16_t scd_persist_altitude;   /* 最近一次 persist_settings 时 RAM 里的海拔 */
    uint64_t slept_us;            /* 驱动累计请求的延时 */
    uint32_t tx_count;            /* 总线事务计数 */
} fake_bus_t;

extern fake_bus_t g_fake;

/* 四颗传感器全部在线，环境为 25 °C / 50 %RH / 600 ppm / PM2.5 = 8 µg/m³ */
void fake_bus_reset(void);
/* 对应固件的 board_sensor_bus_recover()，填进 am_sensors_cfg_t.bus_recover */
bool fake_bus_recover(void);

#ifdef __cplusplus
}
#endif
