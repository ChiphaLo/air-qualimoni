#include "am_upload.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdarg.h>

#define JSON_PER_RECORD 160 /* 单条记录 JSON 的长度上限（实际约 110–140 字节） */

/* 追加格式化文本；放不下时返回 false 且不越界 */
static bool put(char *buf, size_t cap, int *len, const char *fmt, ...)
{
    if (*len < 0 || (size_t)*len >= cap) {
        return false;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *len, cap - (size_t)*len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - (size_t)*len) {
        return false;
    }
    *len += n;
    return true;
}

int am_upload_build_json(char *buf, size_t cap, const char *device, const char *fw, const am_record_t *recs, int n)
{
    int len = 0;
    bool ok = put(buf, cap, &len, "{\"device\":\"%s\",\"fw\":\"%s\",\"period\":%u,\"records\":[", device, fw,
                  (unsigned)AM_REC_PERIOD_S);
    for (int i = 0; ok && i < n; i++) {
        const am_record_t *r = &recs[i];
        ok = put(buf, cap, &len, "%s{\"ts\":%lu", i ? "," : "", (unsigned long)r->ts);
        for (int m = 0; ok && m < AM_M_COUNT; m++) {
            const am_metric_info_t *info = am_metric_info((am_metric_t)m);
            if ((r->valid & AM_BIT(m)) && r->v[m] == r->v[m] && r->v[m] > -1e6f && r->v[m] < 1e6f) {
                ok = put(buf, cap, &len, ",\"%s\":%.*f", info->key, info->decimals + 1, (double)r->v[m]);
            } else {
                ok = put(buf, cap, &len, ",\"%s\":null", info->key);
            }
        }
        ok = ok && put(buf, cap, &len, "}");
    }
    ok = ok && put(buf, cap, &len, "]}");
    return ok ? len : -1;
}

void am_uploader_init(am_uploader_t *u, const am_upload_io_t *io, const char *device, const char *fw, uint32_t cursor_ts)
{
    memset(u, 0, sizeof(*u));
    u->io = *io;
    u->device = device;
    u->fw = fw;
    u->cursor_ts = cursor_ts;
}

static uint32_t backoff_s(uint16_t streak)
{
    uint32_t s = 30;
    for (uint16_t i = 1; i < streak && s < 1800; i++) {
        s *= 2;
    }
    return s > 1800 ? 1800 : s;
}

int am_uploader_step(am_uploader_t *u, uint32_t now, int max_batches)
{
    if (u->retry_at != 0 && now < u->retry_at) {
        return 0;
    }
    am_record_t *recs = malloc(sizeof(am_record_t) * AM_UPLOAD_BATCH);
    size_t cap = (size_t)AM_UPLOAD_BATCH * JSON_PER_RECORD + 256;
    char *body = malloc(cap);
    int sent = 0;
    if (!recs || !body) {
        free(recs);
        free(body);
        return -1;
    }
    for (int b = 0; b < max_batches; b++) {
        int n = u->io.fetch(u->io.ctx, u->cursor_ts, recs, AM_UPLOAD_BATCH);
        if (n <= 0) {
            break;
        }
        int len = am_upload_build_json(body, cap, u->device, u->fw, recs, n);
        if (len < 0) {
            sent = -1;
            break;
        }
        int status = u->io.post(u->io.ctx, body, (size_t)len);
        u->last_status = status;
        if (status >= 200 && status < 300) {
            u->cursor_ts = recs[n - 1].ts;
            u->last_ok_time = now;
            u->fail_streak = 0;
            u->retry_at = 0;
            u->sent_total += (uint32_t)n;
            sent += n;
            if (u->io.save_cursor) {
                u->io.save_cursor(u->io.ctx, u->cursor_ts);
            }
            if (n < AM_UPLOAD_BATCH) {
                break;
            }
        } else {
            /* 不丢数据：游标不动，退避后重试 */
            if (u->fail_streak < UINT16_MAX) {
                u->fail_streak++;
            }
            u->retry_at = now + backoff_s(u->fail_streak);
            sent = -1;
            break;
        }
    }
    free(recs);
    free(body);
    return sent;
}
