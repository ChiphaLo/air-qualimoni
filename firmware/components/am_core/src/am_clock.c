#include "am_clock.h"

#include <stdatomic.h>

/* 读的线程很多（界面、采集、网络），写只发生在开机和对时的时候。
 * 64 位的基准值在 32 位处理器上不是一次读完的，用序号保证读到的是完整的一份。 */
static am_uptime_ms_fn s_uptime;
static atomic_uint s_seq;
static volatile int64_t s_base_ms; /* epoch(ms) - uptime(ms) */
static volatile bool s_synced;

void am_clock_init(am_uptime_ms_fn uptime_ms)
{
    s_uptime = uptime_ms;
    s_base_ms = 0;
    s_synced = false;
    atomic_store(&s_seq, 0);
}

void am_clock_set(uint32_t epoch, bool synced)
{
    int64_t base = (int64_t)epoch * 1000 - s_uptime();
    atomic_fetch_add(&s_seq, 1); /* 奇数：正在写 */
    s_base_ms = base;
    s_synced = synced;
    atomic_fetch_add(&s_seq, 1);
}

uint32_t am_clock_now(void)
{
    int64_t base;
    unsigned seq;
    do {
        seq = atomic_load(&s_seq);
        base = s_base_ms;
    } while ((seq & 1u) || seq != atomic_load(&s_seq));
    int64_t ms = base + s_uptime();
    return ms < 0 ? 0u : (uint32_t)(ms / 1000);
}

bool am_clock_synced(void)
{
    return s_synced;
}

uint32_t am_clock_uptime_s(void)
{
    return (uint32_t)(s_uptime() / 1000);
}
