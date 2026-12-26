/* 空气监测仪核心数据类型。纯 C99，不依赖 ESP-IDF，固件、PC 模拟器、主机测试共用。 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AM_M_PM1 = 0,
    AM_M_PM25,
    AM_M_PM4,
    AM_M_PM10,
    AM_M_CO2,
    AM_M_TEMP,
    AM_M_RH,
    AM_M_VOC,
    AM_M_NOX,
    AM_M_COUNT
} am_metric_t;

#define AM_BIT(m) ((uint16_t)(1u << (m)))

/* 一组测量值；valid 的第 m 位为 1 表示 v[m] 可信。无效值不得当作 0 使用。 */
typedef struct {
    float v[AM_M_COUNT];
    uint16_t valid;
} am_values_t;

/* 每条记录覆盖的时长（秒）：1 Hz 采样按这个时长取均值，存卡、上传都是这个粒度 */
#define AM_REC_PERIOD_S 20u

/* 均值记录。ts 为该时段起点的 Unix 秒（UTC），是 AM_REC_PERIOD_S 的整数倍。 */
typedef struct {
    uint32_t ts;
    uint16_t valid;
    uint16_t flags;
    float v[AM_M_COUNT];
} am_record_t;

#define AM_REC_TIME_EST 0x0001u /* 时间尚未经网络校准，不落盘、不上传 */
#define AM_REC_UNSAVED 0x0002u  /* 等待写入存储卡（只在内存里用） */

typedef enum { AM_LVL_UNKNOWN = 0, AM_LVL_GOOD, AM_LVL_FAIR, AM_LVL_POOR, AM_LVL_BAD } am_level_t;

typedef struct {
    const char *key;   /* 上传 JSON / CSV 表头用的字段名 */
    const char *unit;
    uint8_t decimals;  /* 显示与落盘的小数位 */
    float axis_min;    /* 图表纵轴下限 */
    float axis_span;   /* 图表纵轴最小跨度，避免小波动被放大成锯齿 */
} am_metric_info_t;

const am_metric_info_t *am_metric_info(am_metric_t m);

/* 单项分级与评分（100 最好，0 最差；未知返回 -1） */
am_level_t am_level_of(am_metric_t m, float v);
int am_score_of(am_metric_t m, float v);

/* 分级线，画图用：b[0..2] 依次是 良 / 较差 / 很差 的起点。温湿度没有，返回 false */
bool am_level_bounds(am_metric_t m, float b[3]);
/* 温湿度的舒适区间（"优"）；其他指标没有，返回 false */
bool am_level_comfort(am_metric_t m, float *lo, float *hi);

/* 综合分级：取 PM2.5、PM10、CO2、VOC、NOx 中最差的一项；worst 可为 NULL */
am_level_t am_level_overall(const am_values_t *s, am_metric_t *worst);
int am_score_overall(const am_values_t *s);

/* Unix 秒 → UTC 日历时间 */
void am_civil_from_ts(uint32_t ts, int *year, int *mon, int *day, int *hour, int *min, int *sec);

#ifdef __cplusplus
}
#endif
