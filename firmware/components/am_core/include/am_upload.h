/* 上传：把均值记录（每 AM_REC_PERIOD_S 秒一条）分批 POST 到服务器。传输与取数通过回调注入，逻辑本身可在主机上测试。
 *
 * 协议（服务器端需实现）：
 *   POST <server_url>          Content-Type: application/json
 *   Authorization: Bearer <token>
 *   {"device":"am-1a2b3c","fw":"0.1.0","period":20,"records":[
 *     {"ts":1794700800,"pm1":3.2,"pm25":5.1,"pm4":5.9,"pm10":6.2,"co2":612,"t":23.4,"rh":45.2,"voc":102,"nox":1}, ...]}
 *   period 为每条记录覆盖的秒数（缺省按 60 算）。缺测的字段为 null。
 *   返回 2xx 视为整批已收；同一 ts 可能重发，服务器需按 (device, ts) 去重。 */
#pragma once

#include "am_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AM_UPLOAD_BATCH 60

typedef struct {
    void *ctx;
    /* 取出 ts > after_ts 的记录，升序，返回条数 */
    int (*fetch)(void *ctx, uint32_t after_ts, am_record_t *out, int max);
    /* 发送一批，返回 HTTP 状态码；连不上返回负数 */
    int (*post)(void *ctx, const char *body, size_t len);
    /* 游标前移后调用，用于持久化 */
    void (*save_cursor)(void *ctx, uint32_t cursor_ts);
} am_upload_io_t;

typedef struct {
    am_upload_io_t io;
    const char *device;
    const char *fw;
    uint32_t cursor_ts;     /* 已确认上传的最后一条记录的 ts */
    uint32_t last_ok_time;  /* 最近一次成功的时刻 */
    uint32_t retry_at;      /* 失败退避：此时刻之前不再尝试 */
    uint16_t fail_streak;
    int last_status;        /* 最近一次 post 的返回值；0 表示还没试过 */
    uint32_t sent_total;
} am_uploader_t;

void am_uploader_init(am_uploader_t *u, const am_upload_io_t *io, const char *device, const char *fw, uint32_t cursor_ts);

/* 尝试上传，最多连续发 max_batches 批。返回本次成功上传的条数，失败返回 -1，无事可做返回 0。 */
int am_uploader_step(am_uploader_t *u, uint32_t now, int max_batches);

/* 组装请求体。返回长度，缓冲区不够返回 -1。 */
int am_upload_build_json(char *buf, size_t cap, const char *device, const char *fw, const am_record_t *recs, int n);

#ifdef __cplusplus
}
#endif
