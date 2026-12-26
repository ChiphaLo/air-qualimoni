/* 渲染性能记录：挂在显示器事件上，逐帧记录耗时与重画面积；过渡开始/结束时分段汇总。
 * 一帧 = 一次 REFR_START → REFR_READY 且确实画了东西（有 FLUSH）。
 * 固件里显示驱动自己的 REFR_READY 回调（合成、等 PPA、换页）先于本模块注册，所以帧耗时包含这些。 */
#include "ui_internal.h"

#define N_SESS 24

static struct {
    lv_display_t *disp;
    int64_t t0, t_render, overhead;
    int64_t px;
    ui_perf_session_t sess[N_SESS];
    int n, head;            /* 环形缓冲：最近 N_SESS 段 */
    ui_perf_session_t *cur;
    int64_t cur_begin;
    bool closing; /* 已结束，等收尾帧 */
    bool live;
} p;

static void close_session(void)
{
    if (p.cur && p.live && p.cur->frames > 0) {
        char line[200];
        ui_perf_format(p.cur, line, sizeof(line), false);
        ui_backend_log(line);
    }
    p.cur = NULL;
    p.closing = false;
}

static void disp_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_REFR_START) {
        p.t0 = ui_backend_time_us();
        p.t_render = p.t0;
        p.px = 0;
        p.overhead = 0;
    } else if (code == LV_EVENT_RENDER_START) {
        p.t_render = ui_backend_time_us();
    } else if (code == LV_EVENT_FLUSH_START) {
        const lv_area_t *a = lv_event_get_param(e);
        if (a) {
            int64_t n = (int64_t)lv_area_get_width(a) * lv_area_get_height(a);
            lv_area_t w;
            if (ui_fx_comp_win(&w)) { /* 合成窗口里的不旋转 */
                int32_t cw = LV_MIN(a->x2, w.x2) - LV_MAX(a->x1, w.x1) + 1;
                int32_t ch = LV_MIN(a->y2, w.y2) - LV_MAX(a->y1, w.y1) + 1;
                if (cw > 0 && ch > 0) {
                    n -= (int64_t)cw * ch;
                }
            }
            p.px += n + 1; /* +1：哪怕全在窗口里也算这一帧画过 */
        }
    } else if (code == LV_EVENT_REFR_READY) {
        if (p.px == 0 || !p.cur) {
            return;
        }
        int64_t now = ui_backend_time_us();
        int64_t dt = now - p.t0 - p.overhead;
        ui_perf_session_t *s = p.cur;
        if (p.closing) {
            s->tail_us = dt;
            close_session();
            return;
        }
        int64_t comp = ui_fx_comp_px();
        int64_t rot = p.px;
        if (s->frames == 0) {
            s->first_us = now - p.cur_begin;
            s->first_dt = dt;
        }
        s->frames++;
        s->px_sum += rot;
        s->px_max = rot > s->px_max ? rot : s->px_max;
        s->comp_sum += comp;
        s->render_sum += dt;
        s->render_max = dt > s->render_max ? dt : s->render_max;
        if (p.live && dt > 40000) { /* 慢帧：分出布局（开画之前）占了多少 */
            char line[96];
            snprintf(line, sizeof(line), "[perf] 慢帧 %s 第 %u 帧 %u ms，其中开画前 %u ms，旋转 %u px", s->name,
                     (unsigned)s->frames, (unsigned)(dt / 1000), (unsigned)((p.t_render - p.t0) / 1000), (unsigned)rot);
            ui_backend_log(line);
        }
    }
}

void ui_perf_init(lv_display_t *disp)
{
    bool live = p.live;
    memset(&p, 0, sizeof(p));
    p.live = live;
    p.disp = disp;
    lv_display_add_event_cb(disp, disp_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(disp, disp_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(disp, disp_cb, LV_EVENT_FLUSH_START, NULL);
    lv_display_add_event_cb(disp, disp_cb, LV_EVENT_REFR_READY, NULL);
}

void ui_perf_live_log(bool on)
{
    p.live = on;
}

void ui_perf_begin(const char *name)
{
    ui_perf_end();
    if (p.cur) {
        close_session();
    }
    ui_perf_session_t *s = &p.sess[p.head];
    memset(s, 0, sizeof(*s));
    s->name = name;
    p.head = (p.head + 1) % N_SESS;
    if (p.n < N_SESS) {
        p.n++;
    }
    p.cur = s;
    p.cur_begin = ui_backend_time_us();
}

void ui_perf_end(void)
{
    if (p.cur && !p.closing) {
        p.cur->span_us = ui_backend_time_us() - p.cur_begin;
        p.closing = true;
    }
}

void ui_perf_add_prep(int64_t us)
{
    if (p.cur && !p.closing) {
        p.cur->prep_us += us;
    }
}

void ui_perf_add_ppa(int64_t px)
{
    if (p.cur && !p.closing) {
        p.cur->ppa_px += px;
    }
}

void ui_perf_add_overhead(int64_t us)
{
    p.overhead += us;
}

int ui_perf_sessions(const ui_perf_session_t **out)
{
    /* 按时间先后排好放进一个静态数组 */
    static ui_perf_session_t sorted[N_SESS];
    int start = (p.head - p.n + N_SESS) % N_SESS;
    for (int i = 0; i < p.n; i++) {
        sorted[i] = p.sess[(start + i) % N_SESS];
    }
    *out = sorted;
    return p.n;
}

void ui_perf_clear(void)
{
    p.n = 0;
    p.head = 0;
    p.cur = NULL;
    p.closing = false;
}

void ui_perf_format(const ui_perf_session_t *s, char *out, size_t n, bool header)
{
    if (header) {
        snprintf(out, n, "[perf] %-10s %4s %6s %9s %9s %7s %7s %7s %9s %9s", "过渡", "帧数", "帧率", "每帧平均",
                 "每帧最长", "首帧", "起步", "截图", "合成px/帧", "旋转px/帧");
        return;
    }
    const unsigned f = s->frames ? s->frames : 1;
    /* 帧率按画面开始动到结束算 */
    int64_t anim_us = s->span_us - s->first_us;
    unsigned fps10 = anim_us > 0 ? (unsigned)((int64_t)s->frames * 10000000 / anim_us) : 0;
    snprintf(out, n, "[perf] %-10s %4u %4u.%u %6u.%u ms %6u.%u ms %4u ms %4u ms %4u ms %9u %9u", s->name,
             (unsigned)s->frames,
             fps10 / 10, fps10 % 10, (unsigned)(s->render_sum / f / 1000), (unsigned)(s->render_sum / f / 100 % 10),
             (unsigned)(s->render_max / 1000), (unsigned)(s->render_max / 100 % 10), (unsigned)(s->first_dt / 1000),
             (unsigned)(s->first_us / 1000), (unsigned)(s->prep_us / 1000), (unsigned)(s->comp_sum / f),
             (unsigned)(s->px_sum / f));
}

