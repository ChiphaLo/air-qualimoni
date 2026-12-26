#include "am_history.h"

#include <math.h>
#include <string.h>

void am_history_init(am_history_t *h, am_record_t *storage, uint32_t cap)
{
    memset(h, 0, sizeof(*h));
    h->buf = storage;
    h->cap = cap;
}

void am_history_push(am_history_t *h, const am_record_t *r)
{
    if (h->cap == 0) {
        return;
    }
    h->buf[h->head] = *r;
    h->head = (h->head + 1) % h->cap;
    if (h->count < h->cap) {
        h->count++;
    }
}

uint32_t am_history_count(const am_history_t *h)
{
    return h->count;
}

static am_record_t *rec_at(const am_history_t *h, uint32_t idx)
{
    uint32_t start = (h->head + h->cap - h->count) % h->cap;
    return &h->buf[(start + idx) % h->cap];
}

const am_record_t *am_history_at(const am_history_t *h, uint32_t idx)
{
    return idx < h->count ? rec_at(h, idx) : NULL;
}

static void acc_reset(am_history_t *h)
{
    h->cur_slot = 0;
    h->cur_est = false;
    memset(h->sum, 0, sizeof(h->sum));
    memset(h->n, 0, sizeof(h->n));
}

static bool acc_finish(am_history_t *h, am_record_t *out)
{
    am_record_t r;
    memset(&r, 0, sizeof(r));
    r.ts = h->cur_slot * AM_REC_PERIOD_S;
    r.flags = h->cur_est ? AM_REC_TIME_EST : 0;
    for (int m = 0; m < AM_M_COUNT; m++) {
        if (h->n[m] > 0) {
            r.v[m] = (float)(h->sum[m] / h->n[m]);
            r.valid |= AM_BIT(m);
        }
    }
    acc_reset(h);
    if (r.valid == 0) {
        return false; /* 整个时段没有任何有效数据，不记 */
    }
    am_history_push(h, &r);
    if (out) {
        *out = r;
    }
    return true;
}

bool am_history_feed(am_history_t *h, uint32_t now, bool time_est, const am_values_t *s, am_record_t *out)
{
    uint32_t slot = now / AM_REC_PERIOD_S;
    bool done = false;
    if (h->cur_slot != 0 && slot != h->cur_slot) {
        done = acc_finish(h, out);
    }
    if (h->cur_slot == 0) {
        h->cur_slot = slot;
        h->cur_est = time_est;
    }
    for (int m = 0; m < AM_M_COUNT; m++) {
        if ((s->valid & AM_BIT(m)) && s->v[m] == s->v[m] && h->n[m] < UINT16_MAX) {
            h->sum[m] += s->v[m];
            h->n[m]++;
        }
    }
    return done;
}

uint32_t am_history_fix_time(am_history_t *h, int64_t delta_s, uint16_t set_flags)
{
    uint32_t fixed = 0;
    for (uint32_t i = 0; i < h->count; i++) {
        am_record_t *r = rec_at(h, i);
        if (r->flags & AM_REC_TIME_EST) {
            int64_t ts = (int64_t)r->ts + delta_s;
            /* 对齐到时段边界，保持“ts 为时段起点”的约定 */
            r->ts = ts < 0 ? 0u : (uint32_t)(ts / AM_REC_PERIOD_S * AM_REC_PERIOD_S);
            r->flags &= (uint16_t)~AM_REC_TIME_EST;
            r->flags |= set_flags;
            fixed++;
        }
    }
    acc_reset(h);
    return fixed;
}

void am_history_flag_last(am_history_t *h, uint16_t flags)
{
    if (h->count > 0) {
        rec_at(h, h->count - 1)->flags |= flags;
    }
}

int am_history_take_flagged(am_history_t *h, uint16_t flag, am_record_t *out, int max)
{
    int n = 0;
    for (uint32_t i = 0; i < h->count && n < max; i++) {
        am_record_t *r = rec_at(h, i);
        if (r->flags & flag) {
            r->flags &= (uint16_t)~flag;
            out[n++] = *r;
        }
    }
    return n;
}

uint32_t am_history_latest_ts(const am_history_t *h)
{
    for (uint32_t i = h->count; i > 0; i--) {
        const am_record_t *r = rec_at(h, i - 1);
        if (!(r->flags & AM_REC_TIME_EST)) {
            return r->ts;
        }
    }
    return 0;
}

int am_history_read_after(const am_history_t *h, uint32_t after_ts, am_record_t *out, int max)
{
    int n = 0;
    for (uint32_t i = 0; i < h->count && n < max; i++) {
        const am_record_t *r = rec_at(h, i);
        if (r->ts > after_ts && !(r->flags & AM_REC_TIME_EST)) {
            out[n++] = *r;
        }
    }
    return n;
}

int am_history_series(const am_history_t *h, am_metric_t m, uint32_t t_end, uint32_t span_s, float *out, int n)
{
    if (n <= 0 || span_s == 0 || m < 0 || m >= AM_M_COUNT) {
        return 0;
    }
    enum { MAX_BUCKETS = 256 };
    if (n > MAX_BUCKETS) {
        n = MAX_BUCKETS;
    }
    double sum[MAX_BUCKETS];
    uint16_t cnt[MAX_BUCKETS];
    memset(sum, 0, sizeof(double) * (size_t)n);
    memset(cnt, 0, sizeof(uint16_t) * (size_t)n);

    int64_t t_start = (int64_t)t_end - (int64_t)span_s;
    for (uint32_t i = 0; i < h->count; i++) {
        const am_record_t *r = rec_at(h, i);
        if (!(r->valid & AM_BIT(m))) {
            continue;
        }
        int64_t dt = (int64_t)r->ts - t_start;
        if (dt < 0 || dt >= (int64_t)span_s) {
            continue;
        }
        int b = (int)(dt * n / span_s);
        if (b >= 0 && b < n) {
            sum[b] += r->v[m];
            cnt[b]++;
        }
    }
    int filled = 0;
    for (int b = 0; b < n; b++) {
        if (cnt[b]) {
            out[b] = (float)(sum[b] / cnt[b]);
            filled++;
        } else {
            out[b] = NAN;
        }
    }
    return filled;
}

void am_history_stats(const am_history_t *h, am_metric_t m, uint32_t t_end, uint32_t span_s, am_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    if (m < 0 || m >= AM_M_COUNT) {
        return;
    }
    int64_t t_start = (int64_t)t_end - (int64_t)span_s;
    double sum = 0;
    for (uint32_t i = 0; i < h->count; i++) {
        const am_record_t *r = rec_at(h, i);
        if (!(r->valid & AM_BIT(m)) || (int64_t)r->ts < t_start || (int64_t)r->ts >= (int64_t)t_end) {
            continue;
        }
        float v = r->v[m];
        out->min = (out->n == 0 || v < out->min) ? v : out->min;
        out->max = (out->n == 0 || v > out->max) ? v : out->max;
        sum += v;
        out->n++;
    }
    if (out->n) {
        out->avg = (float)(sum / out->n);
    }
}
