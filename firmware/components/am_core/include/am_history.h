/* 1 Hz 采样 → 每 AM_REC_PERIOD_S 秒一条均值 → 定长环形历史。 */
#pragma once

#include "am_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    am_record_t *buf;
    uint32_t cap;
    uint32_t head;  /* 下一条写入位置 */
    uint32_t count;
    /* 当前时段的累加器 */
    uint32_t cur_slot; /* ts / AM_REC_PERIOD_S；0 表示空 */
    bool cur_est;
    double sum[AM_M_COUNT];
    uint16_t n[AM_M_COUNT];
} am_history_t;

void am_history_init(am_history_t *h, am_record_t *storage, uint32_t cap);

/* 喂入一次采样。跨入新的时段时，把上一时段的均值写入环形区，
 * 返回 true 并（若 out 非空）带出这条记录。 */
bool am_history_feed(am_history_t *h, uint32_t now, bool time_est, const am_values_t *s, am_record_t *out);

/* 直接追加一条记录（开机从存储卡恢复时用） */
void am_history_push(am_history_t *h, const am_record_t *r);

uint32_t am_history_count(const am_history_t *h);
/* idx = 0 为最旧的一条 */
const am_record_t *am_history_at(const am_history_t *h, uint32_t idx);

/* 对时成功后调用：把所有“估计时间”的记录平移 delta 秒并清除标记（同时置上 set_flags），
 * 并丢弃尚未完成的当前时段。返回被修正的记录数。 */
uint32_t am_history_fix_time(am_history_t *h, int64_t delta_s, uint16_t set_flags);

/* 给最新一条记录加标记 */
void am_history_flag_last(am_history_t *h, uint16_t flags);
/* 按从旧到新取出带 flag 的记录并清除该标记，最多 max 条 */
int am_history_take_flagged(am_history_t *h, uint16_t flag, am_record_t *out, int max);
/* 最新一条时间可信的记录的 ts；没有则为 0 */
uint32_t am_history_latest_ts(const am_history_t *h);

/* 取出 ts > after_ts 且时间可信的记录，按时间升序，最多 max 条 */
int am_history_read_after(const am_history_t *h, uint32_t after_ts, am_record_t *out, int max);

/* 把 (t_end - span_s, t_end] 均分为 n 段，每段取均值写入 out；没有数据的段为 NaN。
 * 返回有数据的段数。 */
int am_history_series(const am_history_t *h, am_metric_t m, uint32_t t_end, uint32_t span_s, float *out, int n);

typedef struct {
    float min, max, avg;
    uint32_t n; /* 有值的记录数；为 0 时其余字段无意义 */
} am_stats_t;
/* (t_end - span_s, t_end] 里逐条记录的最低、最高、平均。曲线每段是平均值，从曲线上取最高会漏掉短时的尖峰 */
void am_history_stats(const am_history_t *h, am_metric_t m, uint32_t t_end, uint32_t span_s, am_stats_t *out);

#ifdef __cplusplus
}
#endif
