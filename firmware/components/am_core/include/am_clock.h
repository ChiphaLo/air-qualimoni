/* 设备时钟：单调运行时间 + 可校准的 Unix 时间。
 * 没有 RTC 电池，开机时用上次保存的时间做估计，网络对时后才算已同步。 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 从未对过时的设备开机时用的起点（2026-01-01 00:00:00 UTC），只用于给未校准的记录排序 */
#define AM_EPOCH_FALLBACK 1767225600u

typedef int64_t (*am_uptime_ms_fn)(void);

void am_clock_init(am_uptime_ms_fn uptime_ms);
/* 把当前时刻设为 epoch；synced=false 表示这只是估计值 */
void am_clock_set(uint32_t epoch, bool synced);
uint32_t am_clock_now(void);
bool am_clock_synced(void);
uint32_t am_clock_uptime_s(void);

#ifdef __cplusplus
}
#endif
