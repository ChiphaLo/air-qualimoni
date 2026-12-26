/* 均值记录（每 AM_REC_PERIOD_S 秒一条）的 CSV 落盘：<root>/<年>/<年月日>.csv，按 UTC 日期分文件。
 * 文件名符合 8.3 规则，FAT 不开长文件名也能用。只用标准 C 文件接口。 */
#pragma once

#include "am_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AM_STORE_BACKLOG_DAYS 30 /* 回读时最多向前追溯的天数 */

typedef struct {
    char root[96];
} am_store_t;

/* 记录 ↔ CSV 行（含换行）。format 返回写入长度，parse 成功返回 true。 */
int am_csv_format(const am_record_t *r, char *buf, size_t cap);
bool am_csv_parse(const char *line, am_record_t *r);

int am_store_init(am_store_t *s, const char *root);
int am_store_append(const am_store_t *s, const am_record_t *r);

/* 回调返回 false 则停止扫描 */
typedef bool (*am_store_scan_cb)(const am_record_t *r, void *ctx);
/* 按时间升序遍历 ts > after_ts 的记录；now 用来确定扫描到哪一天。返回遍历到的条数。 */
int am_store_scan(const am_store_t *s, uint32_t after_ts, uint32_t now, am_store_scan_cb cb, void *ctx);
int am_store_read_after(const am_store_t *s, uint32_t after_ts, uint32_t now, am_record_t *out, int max);

#ifdef __cplusplus
}
#endif
