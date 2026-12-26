/* 四颗 Sensirion 传感器的采集调度。每秒调用一次 am_sensors_tick()，
 * 所有 I2C 访问都发生在调用者线程里；其余函数只读写内存，可在加锁后跨线程调用。 */
#pragma once

#include "am_types.h"
#include "sensirion_gas_index_algorithm.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { AM_SENSOR_SPS30 = 0, AM_SENSOR_SCD41, AM_SENSOR_SHT40, AM_SENSOR_SGP41, AM_SENSOR_COUNT } am_sensor_id_t;

typedef enum {
    AM_SS_ABSENT = 0, /* 从未应答 */
    AM_SS_WARMUP,     /* 已应答，尚无可用数据 */
    AM_SS_OK,
    AM_SS_ERROR,      /* 曾经在线，现在连续失败 */
    AM_SS_BAD_DATA,   /* 有应答，但数据不可信：不再更新、超量程，或自检报告风扇 / 激光异常 */
} am_sensor_state_t;

typedef struct {
    am_sensor_state_t state;
    uint32_t err_total;
    uint16_t err_streak;
    int16_t last_err;
    uint32_t last_ok_s;  /* 最近一次通信成功的运行时间 */
    uint32_t dev_status; /* SPS30 状态寄存器 */
} am_sensor_status_t;

#define AM_SPS30_STATUS_SPEED (1u << 21)
#define AM_SPS30_STATUS_LASER (1u << 5)
#define AM_SPS30_STATUS_FAN (1u << 4)
#define AM_SPS30_STATUS_FAULT (AM_SPS30_STATUS_SPEED | AM_SPS30_STATUS_LASER | AM_SPS30_STATUS_FAN)

/* SPS30 插头接触不良（5 V 时断时续）时通信仍可能正常，但读数会冲到几百上千，或者传感器自己复位后停在空闲模式、
 * 再也没有新数据。下面几条用来识别这种情况并重新启动测量。 */
#define AM_SPS_PM_MAX 1000.f   /* 手册量程上限（µg/m³），超出即为坏数据 */
#define AM_SPS_SETTLE_S 30     /* 开始测量后先丢弃这么久的读数：手册给出的最长启动时间 */
#define AM_SPS_NO_DATA_S 15    /* 这么久没有新数据就算停摆；要大于每周一次、持续 10 s 的自动清洁 */
#define AM_SPS_BAD_LIMIT 3     /* 连续这么多帧不可信就标为数据异常 */
#define AM_SPS_RESTART_GAP_S 60 /* 两次重新启动测量的最小间隔，要大于 AM_SPS_SETTLE_S */
#define AM_SPS_JUMP_HOLD_S 10  /* 读数突然跳高时先扣住这么多帧，持续下去才当真 */

typedef struct {
    float temp_offset_c; /* 加到 SHT40 温度上 */
    uint16_t altitude_m; /* SCD41 海拔补偿，0 = 不设置 */
    uint8_t sht_addr;    /* 0 = 依次尝试 0x44、0x45 */
    uint8_t sps30_addr, scd41_addr; /* 0 = 默认地址 */
    /* 重建传感器总线并放开被拉住的 SDA，返回两根线是否都已回到高电平。在采集线程里调用；可为 NULL */
    bool (*bus_recover)(void);
} am_sensors_cfg_t;

#define AM_SGP41_CONDITIONING_S 10 /* 上电后的 NOx 预处理时长，数据手册规定不得超过 10 s */
#define AM_SGP41_RECOND_GAP_S 300  /* 距上次预处理不足这么久就重新上线时，不再做预处理 */

/* SCD41 强制校准（FRC）。数据手册 3.7.1：校准前要在浓度稳定的环境里连续测量 3 分钟以上；
 * 校准结果由传感器自己存进内部 EEPROM（与 persist_settings 用的不是同一块），掉电不丢，不需要存储卡。 */
#define AM_FRC_WARMUP_S 180

/* 校准前还要求读数已稳定：最近 AM_FRC_STABLE_WIN_S 秒里，头 1 分钟和末 1 分钟的均值相差不超过下列值。
 * 刚从室内拿到室外时，壳内空气要几分钟才换完，传感器温度也在降，读数一路下滑；这时校准会把还没到底的
 * 读数当成 430 ppm，之后读数继续往下掉，落到 300 多。 */
#define AM_FRC_STABLE_WIN_S 180
#define AM_FRC_STABLE_PPM 10.f
#define AM_FRC_STABLE_C 0.5f
#define AM_SCD_WIN_N 48 /* 最近的 SCD41 读数，5 s 一帧，约 4 分钟 */

typedef struct {
    uint32_t t_s;
    uint16_t co2;
    int16_t temp_cc; /* SCD41 自身温度，0.01 °C */
} am_scd_sample_t;

/* SCD41 的自动校准（ASC）一律关闭，只用人工的强制校准 */
typedef enum {
    AM_SCD_ASC_UNKNOWN = 0, /* 还没连上 SCD41 */
    AM_SCD_ASC_OFF,         /* 传感器里本来就是关的 */
    AM_SCD_ASC_TURNED_OFF,  /* 本次开机关掉并写进了传感器 EEPROM */
} am_scd_asc_t;

typedef enum {
    AM_FRC_NONE = 0,
    AM_FRC_PENDING,   /* 已请求，等采集线程执行 */
    AM_FRC_OK,
    AM_FRC_FAILED,    /* 通信失败，或传感器返回 0xFFFF */
    AM_FRC_TOO_EARLY, /* 连续测量不足 AM_FRC_WARMUP_S */
    AM_FRC_NO_SENSOR,
    AM_FRC_UNSTABLE,  /* 读数还在变化 */
} am_frc_state_t;

typedef struct {
    am_frc_state_t state;
    int16_t correction_ppm; /* 传感器给出的修正量，仅 AM_FRC_OK 时有效 */
    uint16_t target_ppm;
    uint32_t seq; /* 每出一次结果加 1，界面据此判断结果是不是新的 */
} am_frc_t;

typedef struct {
    am_sensors_cfg_t cfg;
    am_sensor_status_t st[AM_SENSOR_COUNT];
    uint32_t next_probe_s[AM_SENSOR_COUNT];
    float val[AM_M_COUNT];
    uint32_t val_time_s[AM_M_COUNT];
    uint16_t have;
    uint8_t sht_addr_active;
    uint8_t sgp_cond_left;
    bool sgp_cond_any;         /* 本次开机做过预处理 */
    uint32_t sgp_cond_last_s;  /* 最近一次预处理命令的时刻 */
    GasIndexAlgorithmParams voc;
    GasIndexAlgorithmParams nox;
    bool scd_reconfig;
    bool fan_clean_req;
    uint32_t fan_clean_until_s;
    uint32_t sps_status_next_s;
    uint32_t sps_settle_until_s;
    uint32_t sps_ready_s;      /* 最近一次有新数据的时刻 */
    uint32_t sps_restart_at_s; /* 在此之前不再重新启动测量 */
    uint8_t sps_bad_n, sps_jump_n;
    uint8_t tick_ok, tick_fail; /* 本秒内成功、失败的通信次数 */
    uint8_t bus_fail_n;         /* 连续多少个有通信的秒里没有一次成功 */
    bool bus_fault;
    uint32_t bus_retry_s;
    uint32_t bus_recover_n;
    uint32_t scd_since_s; /* SCD41 本次开始周期测量的时刻 */
    am_scd_asc_t scd_asc;
    am_scd_sample_t scd_win[AM_SCD_WIN_N];
    uint8_t scd_win_n, scd_win_head;
    bool frc_req;
    am_frc_t frc;
} am_sensors_t;

void am_sensors_init(am_sensors_t *s, const am_sensors_cfg_t *cfg);
void am_sensors_tick(am_sensors_t *s, uint32_t uptime_s);

/* 取当前值；超过各自时限未更新的量标记为无效 */
void am_sensors_get(const am_sensors_t *s, uint32_t uptime_s, am_values_t *out);
const am_sensor_status_t *am_sensors_status(const am_sensors_t *s, am_sensor_id_t id);
/* 整条总线都不通（而不是某一颗传感器的问题） */
bool am_sensors_bus_fault(const am_sensors_t *s);

void am_sensors_set_temp_offset(am_sensors_t *s, float offset_c);
void am_sensors_set_altitude(am_sensors_t *s, uint16_t altitude_m);
void am_sensors_request_fan_clean(am_sensors_t *s);
bool am_sensors_fan_cleaning(const am_sensors_t *s, uint32_t uptime_s);

/* 下一次 am_sensors_tick() 里按 target_ppm 做一次强制校准（约 1 s，期间阻塞采集线程） */
void am_sensors_request_frc(am_sensors_t *s, uint16_t target_ppm);
const am_frc_t *am_sensors_frc(const am_sensors_t *s);
/* SCD41 已连续周期测量的秒数；不在测量时为 0 */
uint32_t am_sensors_co2_run_s(const am_sensors_t *s, uint32_t uptime_s);
/* CO₂ 读数是否稳定到可以校准；drift_ppm / drift_c 可为 NULL，给出末 1 分钟减头 1 分钟的均值差 */
bool am_sensors_co2_stable(const am_sensors_t *s, uint32_t uptime_s, float *drift_ppm, float *drift_c);

#ifdef __cplusplus
}
#endif
