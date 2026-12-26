#include "fbswap.h"

#include <string.h>

static bool contains(const fbs_rect_t *o, const fbs_rect_t *i)
{
    return i->x1 >= o->x1 && i->x2 <= o->x2 && i->y1 >= o->y1 && i->y2 <= o->y2;
}

static bool intersects(const fbs_rect_t *a, const fbs_rect_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

static void bound(fbs_rect_t *acc, const fbs_rect_t *r)
{
    acc->x1 = r->x1 < acc->x1 ? r->x1 : acc->x1;
    acc->y1 = r->y1 < acc->y1 ? r->y1 : acc->y1;
    acc->x2 = r->x2 > acc->x2 ? r->x2 : acc->x2;
    acc->y2 = r->y2 > acc->y2 ? r->y2 : acc->y2;
}

void fbs_list_clear(fbs_list_t *l)
{
    l->n = 0;
}

static void list_remove(fbs_list_t *l, int i)
{
    l->r[i] = l->r[--l->n];
}

void fbs_list_add(fbs_list_t *l, const fbs_rect_t *in, fbs_overflow_t mode)
{
    if (in->x2 < in->x1 || in->y2 < in->y1) {
        return;
    }
    fbs_rect_t r = *in;
    bool again = true;
    while (again) {
        again = false;
        for (int i = 0; i < l->n; i++) {
            const fbs_rect_t *e = &l->r[i];
            if (contains(e, &r)) {
                return;
            }
            /* 被新矩形包含的旧矩形，以及能与之严丝合缝拼成一个矩形的旧矩形：并进来再从头查一遍 */
            bool merge = contains(&r, e) ||
                         (e->x1 == r.x1 && e->x2 == r.x2 && e->y1 <= r.y2 + 1 && r.y1 <= e->y2 + 1) ||
                         (e->y1 == r.y1 && e->y2 == r.y2 && e->x1 <= r.x2 + 1 && r.x1 <= e->x2 + 1);
            if (merge) {
                bound(&r, e);
                list_remove(l, i);
                again = true;
                break;
            }
        }
    }
    if (l->n < FBS_MAX_RECTS) {
        l->r[l->n++] = r;
    } else if (mode == FBS_GROW) {
        for (int i = 0; i < l->n; i++) {
            bound(&r, &l->r[i]);
        }
        l->r[0] = r;
        l->n = 1;
    }
    /* FBS_SHRINK：放不下就不记，结果只会偏小 */
}

int64_t fbs_list_area(const fbs_list_t *l)
{
    int64_t a = 0;
    for (int i = 0; i < l->n; i++) {
        a += (int64_t)(l->r[i].x2 - l->r[i].x1 + 1) * (l->r[i].y2 - l->r[i].y1 + 1);
    }
    return a;
}

int fbs_rect_subtract(const fbs_rect_t *a, const fbs_rect_t *b, fbs_rect_t out[4])
{
    if (!intersects(a, b)) {
        out[0] = *a;
        return 1;
    }
    int n = 0;
    int32_t y1 = a->y1, y2 = a->y2;
    if (b->y1 > a->y1) { /* 上 */
        out[n++] = (fbs_rect_t){a->x1, a->y1, a->x2, b->y1 - 1};
        y1 = b->y1;
    }
    if (b->y2 < a->y2) { /* 下 */
        out[n++] = (fbs_rect_t){a->x1, b->y2 + 1, a->x2, a->y2};
        y2 = b->y2;
    }
    if (b->x1 > a->x1) { /* 左 */
        out[n++] = (fbs_rect_t){a->x1, y1, b->x1 - 1, y2};
    }
    if (b->x2 < a->x2) { /* 右 */
        out[n++] = (fbs_rect_t){b->x2 + 1, y1, a->x2, y2};
    }
    return n;
}

void fbs_list_subtract(fbs_list_t *out, const fbs_list_t *a, const fbs_list_t *sub)
{
    /* 两个工作区轮流用：每减一个矩形，所有碎片都过一遍 */
    static fbs_rect_t buf[2][FBS_MAX_RECTS * 4];
    int n = a->n;
    memcpy(buf[0], a->r, sizeof(fbs_rect_t) * (size_t)n);
    int cur = 0;
    for (int k = 0; k < sub->n && n > 0; k++) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            if (m + 4 > FBS_MAX_RECTS * 4) {
                *out = *a;
                return;
            }
            m += fbs_rect_subtract(&buf[cur][i], &sub->r[k], &buf[cur ^ 1][m]);
        }
        cur ^= 1;
        n = m;
    }
    if (n > FBS_MAX_RECTS) {
        *out = *a;
        return;
    }
    memcpy(out->r, buf[cur], sizeof(fbs_rect_t) * (size_t)n);
    out->n = n;
}

void fbs_phys_size(const fbs_geom_t *g, int32_t *pw, int32_t *ph)
{
    bool swap = g->rot == 90 || g->rot == 270;
    *pw = swap ? g->h : g->w;
    *ph = swap ? g->w : g->h;
}

void fbs_map_point(const fbs_geom_t *g, int32_t x, int32_t y, int32_t *px, int32_t *py)
{
    switch (g->rot) {
    case 90: /* 逆时针 90°：右上角转到左上角 */
        *px = y;
        *py = g->w - 1 - x;
        break;
    case 180:
        *px = g->w - 1 - x;
        *py = g->h - 1 - y;
        break;
    case 270:
        *px = g->h - 1 - y;
        *py = x;
        break;
    default:
        *px = x;
        *py = y;
        break;
    }
}

void fbs_map_rect(const fbs_geom_t *g, const fbs_rect_t *in, fbs_rect_t *out)
{
    int32_t ax, ay, bx, by;
    fbs_map_point(g, in->x1, in->y1, &ax, &ay);
    fbs_map_point(g, in->x2, in->y2, &bx, &by);
    out->x1 = ax < bx ? ax : bx;
    out->x2 = ax < bx ? bx : ax;
    out->y1 = ay < by ? ay : by;
    out->y2 = ay < by ? by : ay;
}

void fbs_unmap_point(const fbs_geom_t *g, int32_t px, int32_t py, int32_t *x, int32_t *y)
{
    switch (g->rot) {
    case 90:
        *x = g->w - 1 - py;
        *y = px;
        break;
    case 180:
        *x = g->w - 1 - px;
        *y = g->h - 1 - py;
        break;
    case 270:
        *x = py;
        *y = g->h - 1 - px;
        break;
    default:
        *x = px;
        *y = py;
        break;
    }
}

void fbs_init(fbs_t *s, const fbs_geom_t *g, int n_fb)
{
    memset(s, 0, sizeof(*s));
    s->g = *g;
    s->n_fb = n_fb < 1 ? 1 : (n_fb > FBS_MAX_FB ? FBS_MAX_FB : n_fb);
    s->scan = 0;
    s->queued = -1;
    s->latest = 0;
    s->back = -1;
}

int fbs_pick_back(const fbs_t *s)
{
    if (s->n_fb == 1) {
        return 0; /* 单缓冲：直接画在扫描中的缓冲上（会撕裂，只作退路） */
    }
    int best = -1;
    int64_t best_area = 0;
    for (int i = 0; i < s->n_fb; i++) {
        if (i == s->scan || i == s->queued) {
            continue;
        }
        int64_t a = fbs_list_area(&s->miss[i]);
        if (best < 0 || a < best_area) {
            best = i;
            best_area = a;
        }
    }
    return best;
}

void fbs_note_invalid(fbs_t *s, const fbs_rect_t *r)
{
    /* 一帧画到一半时 LVGL 也会发 INVALIDATE_AREA（get_max_row 用 (0,0) 起的探测区域试探取整规则），
     * 那不是真的作废；真的作废在渲染中也会被 LVGL 丢弃。所以只收开画之前的 */
    if (s->back >= 0) {
        return;
    }
    fbs_list_add(&s->dirty, r, FBS_SHRINK);
}

void fbs_begin(fbs_t *s, int b, fbs_list_t *copies)
{
    s->back = b;
    if (b == s->latest) {
        fbs_list_clear(copies);
    } else {
        fbs_list_subtract(copies, &s->miss[b], &s->dirty);
    }
    s->copied_px += fbs_list_area(copies);
    fbs_list_clear(&s->miss[b]);
    fbs_list_clear(&s->dirty);
    fbs_list_clear(&s->drawn);
}

void fbs_note_drawn(fbs_t *s, const fbs_rect_t *r)
{
    s->drawn_px += (int64_t)(r->x2 - r->x1 + 1) * (r->y2 - r->y1 + 1);
    fbs_list_add(&s->drawn, r, FBS_GROW);
}

void fbs_present(fbs_t *s)
{
    int b = s->back;
    if (b < 0) {
        return;
    }
    for (int i = 0; i < s->n_fb; i++) {
        if (i == b) {
            continue;
        }
        for (int k = 0; k < s->drawn.n; k++) {
            fbs_list_add(&s->miss[i], &s->drawn.r[k], FBS_GROW);
        }
    }
    s->latest = b;
    s->back = -1;
    s->frames++;
    if (s->n_fb == 1) {
        return;
    }
    s->queued = b;
}

void fbs_latched(fbs_t *s)
{
    if (s->queued >= 0) {
        s->scan = s->queued;
        s->queued = -1;
    }
}

static bool rect_and(fbs_rect_t *o, const fbs_rect_t *a, const fbs_rect_t *b)
{
    o->x1 = a->x1 > b->x1 ? a->x1 : b->x1;
    o->y1 = a->y1 > b->y1 ? a->y1 : b->y1;
    o->x2 = a->x2 < b->x2 ? a->x2 : b->x2;
    o->y2 = a->y2 < b->y2 ? a->y2 : b->y2;
    return o->x1 <= o->x2 && o->y1 <= o->y2;
}

int fbs_comp_plan(const fbs_geom_t *g, const fbs_rect_t *win_in, const fbs_comp_layer_t *layers, int n,
                  fbs_comp_op_t *ops, int max)
{
    if (n < 0 || n > FBS_COMP_MAX_LAYERS) {
        return -1;
    }
    const fbs_rect_t screen = {0, 0, g->w - 1, g->h - 1};
    fbs_rect_t win;
    if (!rect_and(&win, win_in, &screen)) {
        return 0;
    }
    /* 从上往下：每层可见的部分 = 落在窗口里的部分 − 上面各层已盖住的 */
    fbs_list_t vis[FBS_COMP_MAX_LAYERS], covered, one;
    fbs_list_clear(&covered);
    for (int i = 0; i < n; i++) {
        fbs_list_clear(&vis[i]);
        const fbs_rect_t lr = {layers[i].x, layers[i].y, layers[i].x + layers[i].w - 1, layers[i].y + layers[i].h - 1};
        fbs_rect_t r;
        if (layers[i].w <= 0 || layers[i].h <= 0 || !rect_and(&r, &lr, &win)) {
            continue;
        }
        fbs_list_clear(&one);
        fbs_list_add(&one, &r, FBS_GROW);
        fbs_list_subtract(&vis[i], &one, &covered);
        fbs_list_add(&covered, &r, FBS_SHRINK); /* 少记只会让下层多拷，被上层随后盖掉 */
    }
    fbs_list_t fill;
    fbs_list_clear(&one);
    fbs_list_add(&one, &win, FBS_GROW);
    fbs_list_subtract(&fill, &one, &covered);

    int k = 0;
    for (int i = 0; i < fill.n; i++) {
        if (k >= max) {
            return -1;
        }
        fbs_comp_op_t *op = &ops[k++];
        op->layer = -1;
        op->ldst = fill.r[i];
        fbs_map_rect(g, &op->ldst, &op->dst);
        op->src = op->dst;
    }
    for (int i = n - 1; i >= 0; i--) {
        const fbs_geom_t tg = {layers[i].w, layers[i].h, g->rot};
        for (int j = 0; j < vis[i].n; j++) {
            if (k >= max) {
                return -1;
            }
            fbs_comp_op_t *op = &ops[k++];
            op->layer = i;
            op->ldst = vis[i].r[j];
            fbs_map_rect(g, &op->ldst, &op->dst);
            const fbs_rect_t rel = {op->ldst.x1 - layers[i].x, op->ldst.y1 - layers[i].y, op->ldst.x2 - layers[i].x,
                                    op->ldst.y2 - layers[i].y};
            fbs_map_rect(&tg, &rel, &op->src);
        }
    }
    return k;
}
