#include "am_store.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define am_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define am_mkdir(p) mkdir((p), 0775)
#endif

static const char CSV_HEADER[] = "ts,utc,pm1,pm25,pm4,pm10,co2,t,rh,voc,nox\n";

int am_csv_format(const am_record_t *r, char *buf, size_t cap)
{
    int y, mo, d, h, mi, s;
    am_civil_from_ts(r->ts, &y, &mo, &d, &h, &mi, &s);
    int n = snprintf(buf, cap, "%lu,%04d-%02d-%02dT%02d:%02d:%02dZ", (unsigned long)r->ts, y, mo, d, h, mi, s);
    for (int m = 0; m < AM_M_COUNT && n > 0 && (size_t)n < cap; m++) {
        if (r->valid & AM_BIT(m)) {
            n += snprintf(buf + n, cap - (size_t)n, ",%.*f", am_metric_info((am_metric_t)m)->decimals + 1,
                          (double)r->v[m]);
        } else {
            n += snprintf(buf + n, cap - (size_t)n, ",");
        }
    }
    if (n < 0 || (size_t)n + 2 > cap) {
        return -1;
    }
    buf[n++] = '\n';
    buf[n] = '\0';
    return n;
}

bool am_csv_parse(const char *line, am_record_t *r)
{
    if (line[0] < '0' || line[0] > '9') {
        return false; /* 表头或空行 */
    }
    char *end;
    unsigned long ts = strtoul(line, &end, 10);
    if (*end != ',' || ts == 0) {
        return false;
    }
    const char *p = strchr(end + 1, ','); /* 跳过可读时间列 */
    if (!p) {
        return false;
    }
    memset(r, 0, sizeof(*r));
    r->ts = (uint32_t)ts;
    for (int m = 0; m < AM_M_COUNT; m++) {
        p++; /* 跳过逗号 */
        if (*p != ',' && *p != '\0' && *p != '\n' && *p != '\r') {
            float v = strtof(p, &end);
            if (end == p) {
                return false;
            }
            r->v[m] = v;
            r->valid |= AM_BIT(m);
            p = end;
        }
        if (m < AM_M_COUNT - 1 && *p != ',') {
            return false; /* 行被截断（掉电时最后一行可能不完整） */
        }
    }
    return r->valid != 0;
}

static void day_path(const am_store_t *s, uint32_t day, char *out, size_t cap, char *dir, size_t dir_cap)
{
    int y, mo, d;
    am_civil_from_ts(day * 86400u, &y, &mo, &d, NULL, NULL, NULL);
    if (dir) {
        snprintf(dir, dir_cap, "%s/%04d", s->root, y);
    }
    snprintf(out, cap, "%s/%04d/%04d%02d%02d.csv", s->root, y, y, mo, d);
}

int am_store_init(am_store_t *s, const char *root)
{
    snprintf(s->root, sizeof(s->root), "%s", root);
    if (am_mkdir(s->root) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

int am_store_append(const am_store_t *s, const am_record_t *r)
{
    char path[160], dir[128], line[192];
    day_path(s, r->ts / 86400u, path, sizeof(path), dir, sizeof(dir));
    int len = am_csv_format(r, line, sizeof(line));
    if (len < 0) {
        return -1;
    }
    FILE *f = fopen(path, "ab");
    if (!f) {
        if (am_mkdir(dir) != 0 && errno != EEXIST) {
            return -1;
        }
        f = fopen(path, "ab");
        if (!f) {
            return -1;
        }
    }
    int rc = 0;
    if (fseek(f, 0, SEEK_END) == 0 && ftell(f) == 0) {
        if (fputs(CSV_HEADER, f) < 0) {
            rc = -1;
        }
    }
    if (rc == 0 && fwrite(line, 1, (size_t)len, f) != (size_t)len) {
        rc = -1;
    }
    if (fclose(f) != 0) {
        rc = -1;
    }
    return rc;
}

int am_store_scan(const am_store_t *s, uint32_t after_ts, uint32_t now, am_store_scan_cb cb, void *ctx)
{
    uint32_t last_day = now / 86400u;
    uint32_t first_day = after_ts / 86400u;
    if (last_day > AM_STORE_BACKLOG_DAYS && first_day < last_day - AM_STORE_BACKLOG_DAYS) {
        first_day = last_day - AM_STORE_BACKLOG_DAYS;
    }
    int total = 0;
    char path[160], line[192];
    am_record_t r;
    for (uint32_t day = first_day; day <= last_day; day++) {
        day_path(s, day, path, sizeof(path), NULL, 0);
        FILE *f = fopen(path, "rb");
        if (!f) {
            continue;
        }
        bool stop = false;
        while (!stop && fgets(line, sizeof(line), f)) {
            if (am_csv_parse(line, &r) && r.ts > after_ts) {
                total++;
                if (!cb(&r, ctx)) {
                    stop = true;
                }
            }
        }
        fclose(f);
        if (stop) {
            break;
        }
    }
    return total;
}

typedef struct {
    am_record_t *out;
    int max;
    int n;
} read_ctx_t;

static bool read_cb(const am_record_t *r, void *ctx)
{
    read_ctx_t *c = ctx;
    c->out[c->n++] = *r;
    return c->n < c->max;
}

int am_store_read_after(const am_store_t *s, uint32_t after_ts, uint32_t now, am_record_t *out, int max)
{
    if (max <= 0) {
        return 0;
    }
    read_ctx_t c = {out, max, 0};
    am_store_scan(s, after_ts, now, read_cb, &c);
    return c.n;
}
