/* fbswap 单元测试：在小画布上模拟"局部重画 + 旋转写入 + 多帧缓冲换页"，
 * 每次换页后把交出的那块缓冲反向旋转，与参考画面逐像素比对；同时检查从不写正在扫描或排队的缓冲。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fbswap.h"

static int s_checks, s_fails;
#define FCHECK(c)                                                  \
    do {                                                           \
        s_checks++;                                                \
        if (!(c)) {                                                \
            s_fails++;                                             \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);  \
        }                                                          \
    } while (0)

static fbs_rect_t R(int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    return (fbs_rect_t){x1, y1, x2, y2};
}

static void test_rects(void)
{
    fbs_rect_t o[4];
    fbs_rect_t a = R(0, 0, 9, 9);
    FCHECK(fbs_rect_subtract(&a, &(fbs_rect_t){20, 20, 30, 30}, o) == 1 && o[0].x2 == 9);
    FCHECK(fbs_rect_subtract(&a, &(fbs_rect_t){-5, -5, 20, 20}, o) == 0);
    int n = fbs_rect_subtract(&a, &(fbs_rect_t){3, 3, 5, 5}, o);
    int64_t area = 0;
    for (int i = 0; i < n; i++) {
        area += (int64_t)(o[i].x2 - o[i].x1 + 1) * (o[i].y2 - o[i].y1 + 1);
    }
    FCHECK(n == 4 && area == 100 - 9);

    fbs_list_t l;
    fbs_list_clear(&l);
    fbs_list_add(&l, &(fbs_rect_t){0, 0, 99, 9}, FBS_GROW);
    fbs_list_add(&l, &(fbs_rect_t){0, 10, 99, 19}, FBS_GROW); /* 竖向相接、同宽 → 合并 */
    FCHECK(l.n == 1 && l.r[0].y2 == 19);
    fbs_list_add(&l, &(fbs_rect_t){10, 5, 20, 8}, FBS_GROW); /* 被包含 → 忽略 */
    FCHECK(l.n == 1);
    fbs_list_add(&l, &(fbs_rect_t){200, 0, 210, 5}, FBS_GROW);
    FCHECK(l.n == 2 && fbs_list_area(&l) == 2000 + 66);
    fbs_list_add(&l, &(fbs_rect_t){5, 5, 4, 4}, FBS_GROW); /* 空矩形 */
    FCHECK(l.n == 2);

    /* 溢出：GROW 合并成外接矩形，SHRINK 丢弃新来的 */
    fbs_list_t g, s;
    fbs_list_clear(&g);
    fbs_list_clear(&s);
    for (int i = 0; i < FBS_MAX_RECTS + 3; i++) {
        fbs_rect_t r = R(i * 3, i * 2, i * 3, i * 2);
        fbs_list_add(&g, &r, FBS_GROW);
        fbs_list_add(&s, &r, FBS_SHRINK);
    }
    FCHECK(g.n <= FBS_MAX_RECTS && g.r[0].x1 == 0);
    int32_t maxx = 0;
    for (int i = 0; i < g.n; i++) {
        maxx = g.r[i].x2 > maxx ? g.r[i].x2 : maxx;
    }
    FCHECK(maxx == (FBS_MAX_RECTS + 2) * 3);
    FCHECK(s.n == FBS_MAX_RECTS && fbs_list_area(&s) == FBS_MAX_RECTS);

    /* 列表相减 */
    fbs_list_t miss, dirty, out;
    fbs_list_clear(&miss);
    fbs_list_clear(&dirty);
    fbs_list_add(&miss, &(fbs_rect_t){0, 0, 99, 99}, FBS_GROW);
    fbs_list_add(&dirty, &(fbs_rect_t){0, 0, 99, 49}, FBS_SHRINK);
    fbs_list_subtract(&out, &miss, &dirty);
    FCHECK(out.n == 1 && out.r[0].y1 == 50 && fbs_list_area(&out) == 5000);
    fbs_list_add(&dirty, &(fbs_rect_t){0, 50, 99, 99}, FBS_SHRINK);
    fbs_list_subtract(&out, &miss, &dirty);
    FCHECK(out.n == 0);
}

static void test_mapping(void)
{
    static const int rots[4] = {0, 90, 180, 270};
    for (int k = 0; k < 4; k++) {
        fbs_geom_t g = {7, 5, rots[k]};
        int32_t pw, ph;
        fbs_phys_size(&g, &pw, &ph);
        FCHECK(pw * ph == 35);
        int ok = 1;
        static uint8_t hit[64];
        memset(hit, 0, sizeof(hit));
        for (int32_t y = 0; y < 5; y++) {
            for (int32_t x = 0; x < 7; x++) {
                int32_t px, py, bx, by;
                fbs_map_point(&g, x, y, &px, &py);
                ok &= px >= 0 && px < pw && py >= 0 && py < ph;
                fbs_unmap_point(&g, px, py, &bx, &by);
                ok &= bx == x && by == y;
                if (px >= 0 && px < pw && py >= 0 && py < ph) {
                    hit[py * pw + px]++;
                }
            }
        }
        for (int i = 0; i < 35; i++) {
            ok &= hit[i] == 1; /* 一一对应 */
        }
        FCHECK(ok);
        fbs_rect_t pr;
        fbs_map_rect(&g, &(fbs_rect_t){1, 2, 4, 3}, &pr);
        FCHECK((pr.x2 - pr.x1 + 1) * (pr.y2 - pr.y1 + 1) == 8);
    }
    /* 逆时针 90°：横屏右上角落在竖屏左上角，左上角落在左下角；1280×720 → 720×1280 */
    fbs_geom_t g = {1280, 720, 90};
    int32_t px, py;
    fbs_map_point(&g, 1279, 0, &px, &py);
    FCHECK(px == 0 && py == 0);
    fbs_map_point(&g, 0, 0, &px, &py);
    FCHECK(px == 0 && py == 1279);
    int32_t pw, ph;
    fbs_phys_size(&g, &pw, &ph);
    FCHECK(pw == 720 && ph == 1280);
    g.rot = 270;
    fbs_map_point(&g, 0, 0, &px, &py);
    FCHECK(px == 719 && py == 0);
}

/* ── 换页模拟 ── */
#define SW 48
#define SH 30

static uint32_t s_rng;
static uint32_t rnd(uint32_t n)
{
    s_rng = s_rng * 1103515245u + 12345u;
    return (s_rng >> 8) % n;
}

static fbs_rect_t rnd_rect(void)
{
    int32_t x1 = (int32_t)rnd(SW), y1 = (int32_t)rnd(SH);
    int32_t w = 1 + (int32_t)rnd(rnd(4) == 0 ? SW : 10), h = 1 + (int32_t)rnd(rnd(4) == 0 ? SH : 8);
    fbs_rect_t r = {x1, y1, x1 + w - 1, y1 + h - 1};
    r.x2 = r.x2 >= SW ? SW - 1 : r.x2;
    r.y2 = r.y2 >= SH ? SH - 1 : r.y2;
    return r;
}

static void sim_run(int rot, int n_fb, uint32_t seed, int frames, int *mismatch, int *bad_write, int64_t *copied)
{
    static uint16_t truth[SH][SW];
    static uint16_t fb[FBS_MAX_FB][SW * SH];
    fbs_geom_t g = {SW, SH, rot};
    int32_t pw, ph;
    fbs_phys_size(&g, &pw, &ph);
    memset(truth, 0, sizeof(truth));
    memset(fb, 0, sizeof(fb));
    fbs_t s;
    fbs_init(&s, &g, n_fb);
    s_rng = seed;
    *mismatch = *bad_write = 0;

    for (int f = 1; f <= frames; f++) {
        /* 本帧作废的区域；LVGL 实际重画的是合并后的区域（这里随机取原样或外接矩形，都是超集） */
        fbs_rect_t inv[40];
        int n_inv = (int)rnd(5);
        if (rnd(13) == 0) {
            n_inv = 40; /* 偶尔一帧里有大量碎片，触发列表溢出 */
        }
        for (int i = 0; i < n_inv; i++) {
            inv[i] = rnd_rect();
            fbs_note_invalid(&s, &inv[i]);
        }
        if (rnd(3) == 0) {
            fbs_latched(&s); /* 两帧之间来过一次帧消隐 */
        }
        if (n_inv == 0) {
            continue; /* LVGL 没有要画的就不会开画 */
        }
        fbs_rect_t redraw[40];
        int n_redraw = n_inv;
        memcpy(redraw, inv, sizeof(fbs_rect_t) * (size_t)n_inv);
        if (rnd(3) == 0) {
            for (int i = 1; i < n_inv; i++) {
                redraw[0].x1 = inv[i].x1 < redraw[0].x1 ? inv[i].x1 : redraw[0].x1;
                redraw[0].y1 = inv[i].y1 < redraw[0].y1 ? inv[i].y1 : redraw[0].y1;
                redraw[0].x2 = inv[i].x2 > redraw[0].x2 ? inv[i].x2 : redraw[0].x2;
                redraw[0].y2 = inv[i].y2 > redraw[0].y2 ? inv[i].y2 : redraw[0].y2;
            }
            n_redraw = 1;
        }

        int b = fbs_pick_back(&s);
        while (b < 0) { /* 等帧消隐 */
            fbs_latched(&s);
            s.waits++;
            b = fbs_pick_back(&s);
        }
        if (n_fb > 1 && (b == s.scan || b == s.queued)) {
            (*bad_write)++;
        }
        int src = s.latest;
        fbs_list_t copies;
        fbs_begin(&s, b, &copies);
        for (int i = 0; i < copies.n; i++) {
            fbs_rect_t p;
            fbs_map_rect(&g, &copies.r[i], &p);
            for (int32_t y = p.y1; y <= p.y2; y++) {
                for (int32_t x = p.x1; x <= p.x2; x++) {
                    fb[b][y * pw + x] = fb[src][y * pw + x];
                }
            }
        }
        /* 重画：参考画面先更新，再按块（每块最多 7 行，模拟局部刷新）旋转写入后台缓冲 */
        for (int i = 0; i < n_redraw; i++) {
            for (int32_t y = redraw[i].y1; y <= redraw[i].y2; y++) {
                for (int32_t x = redraw[i].x1; x <= redraw[i].x2; x++) {
                    truth[y][x] = (uint16_t)(f * 7 + x + y);
                }
            }
        }
        for (int i = 0; i < n_redraw; i++) {
            for (int32_t y0 = redraw[i].y1; y0 <= redraw[i].y2; y0 += 7) {
                fbs_rect_t chunk = {redraw[i].x1, y0, redraw[i].x2, y0 + 6 > redraw[i].y2 ? redraw[i].y2 : y0 + 6};
                fbs_note_drawn(&s, &chunk);
                for (int32_t y = chunk.y1; y <= chunk.y2; y++) {
                    for (int32_t x = chunk.x1; x <= chunk.x2; x++) {
                        int32_t px, py;
                        fbs_map_point(&g, x, y, &px, &py);
                        fb[b][py * pw + px] = truth[y][x];
                    }
                }
            }
        }
        fbs_present(&s);
        for (int32_t y = 0; y < SH; y++) {
            for (int32_t x = 0; x < SW; x++) {
                int32_t px, py;
                fbs_map_point(&g, x, y, &px, &py);
                if (fb[b][py * pw + px] != truth[y][x]) {
                    (*mismatch)++;
                    y = SH;
                    break;
                }
            }
        }
    }
    *copied = s.copied_px;
}

static void test_swap_sim(void)
{
    static const int rots[4] = {0, 90, 180, 270};
    for (int n_fb = 2; n_fb <= 3; n_fb++) {
        for (int k = 0; k < 4; k++) {
            for (uint32_t seed = 1; seed <= 6; seed++) {
                int mismatch, bad;
                int64_t copied;
                sim_run(rots[k], n_fb, seed * 7919u + (uint32_t)n_fb, 600, &mismatch, &bad, &copied);
                FCHECK(mismatch == 0);
                FCHECK(bad == 0);
            }
        }
    }
}

/* 动画稳定后（每帧作废同一块），后台缓冲不需要任何补拷 */
static void test_steady_animation(void)
{
    for (int n_fb = 2; n_fb <= 3; n_fb++) {
        fbs_geom_t g = {1280, 720, 90};
        fbs_t s;
        fbs_init(&s, &g, n_fb);
        fbs_rect_t r = {112, 0, 1279, 719};
        int64_t copied_after_warmup = 0;
        for (int f = 0; f < 20; f++) {
            fbs_note_invalid(&s, &r);
            int b = fbs_pick_back(&s);
            while (b < 0) {
                fbs_latched(&s);
                b = fbs_pick_back(&s);
            }
            fbs_list_t copies;
            fbs_begin(&s, b, &copies);
            if (f >= n_fb) {
                copied_after_warmup += fbs_list_area(&copies);
            }
            for (int32_t y = 0; y < 720; y += 80) {
                fbs_rect_t c = {112, y, 1279, y + 79};
                fbs_note_drawn(&s, &c);
            }
            fbs_present(&s);
            fbs_latched(&s);
        }
        FCHECK(copied_after_warmup == 0);
    }
    /* 小区域动画（例如数字滚动）之后紧跟一帧别处的改动：只补拷上一帧那一小块 */
    fbs_geom_t g = {1280, 720, 90};
    fbs_t s;
    fbs_init(&s, &g, 2);
    fbs_rect_t a = {100, 100, 199, 149}, b2 = {600, 300, 649, 349};
    fbs_list_t copies;
    fbs_note_invalid(&s, &a);
    fbs_begin(&s, fbs_pick_back(&s), &copies);
    fbs_note_drawn(&s, &a);
    fbs_present(&s);
    fbs_latched(&s);
    fbs_note_invalid(&s, &b2);
    fbs_begin(&s, fbs_pick_back(&s), &copies);
    FCHECK(copies.n == 1 && fbs_list_area(&copies) == 100 * 50);

    /* 开画之后收到的作废（LVGL 在 get_max_row 里发的探测区域）不算：下一帧照样补拷那里 */
    fbs_rect_t probe = {100, 100, 100, 179};
    fbs_note_invalid(&s, &probe);
    fbs_note_drawn(&s, &b2);
    fbs_present(&s);
    FCHECK(s.dirty.n == 0);
    fbs_latched(&s);
    fbs_note_invalid(&s, &probe);
    FCHECK(s.dirty.n == 1);
}

/* ── 合成层：随机摆放几张纹理，按 fbs_comp_plan 的操作逐块拷进竖屏缓冲，反向旋转后与逐像素叠出来的期望画面比对 ── */
#define CW 40
#define CH 24
#define TMAX (CW * 2)

static void test_comp(void)
{
    static const int rots[4] = {0, 90, 180, 270};
    static uint16_t tex_l[FBS_COMP_MAX_LAYERS][TMAX * TMAX]; /* 横屏内容 */
    static uint16_t tex_p[FBS_COMP_MAX_LAYERS][TMAX * TMAX]; /* 按纹理几何旋转后的存放 */
    static uint16_t fb[CW * CH], before[CW * CH];
    fbs_comp_op_t ops[FBS_COMP_MAX_OPS];
    int bad = 0, outside = 0, runs = 0, overflow = 0;
    s_rng = 777;
    for (int it = 0; it < 4000; it++) {
        const int rot = rots[it % 4];
        const fbs_geom_t g = {CW, CH, rot};
        int32_t pw, ph;
        fbs_phys_size(&g, &pw, &ph);
        const int n = (int)rnd(FBS_COMP_MAX_LAYERS + 1);
        fbs_comp_layer_t L[FBS_COMP_MAX_LAYERS];
        for (int i = 0; i < n; i++) {
            L[i].w = 1 + (int32_t)rnd(rnd(3) == 0 ? TMAX : CW);
            L[i].h = 1 + (int32_t)rnd(rnd(3) == 0 ? TMAX : CH);
            L[i].x = (int32_t)rnd(CW + L[i].w) - L[i].w + (int32_t)rnd(3) - 1;
            L[i].y = (int32_t)rnd(CH + L[i].h) - L[i].h + (int32_t)rnd(3) - 1;
            const fbs_geom_t tg = {L[i].w, L[i].h, rot};
            int32_t tpw, tph;
            fbs_phys_size(&tg, &tpw, &tph);
            for (int32_t y = 0; y < L[i].h; y++) {
                for (int32_t x = 0; x < L[i].w; x++) {
                    uint16_t v = (uint16_t)(1000 * (i + 1) + rnd(1000));
                    int32_t px, py;
                    fbs_map_point(&tg, x, y, &px, &py);
                    tex_l[i][y * L[i].w + x] = v;
                    tex_p[i][py * tpw + px] = v;
                }
            }
        }
        fbs_rect_t win = {(int32_t)rnd(CW) - 2, (int32_t)rnd(CH) - 2, 0, 0};
        win.x2 = win.x1 + (int32_t)rnd(CW + 2);
        win.y2 = win.y1 + (int32_t)rnd(CH + 2);
        if (rnd(4) == 0) {
            win = (fbs_rect_t){0, 0, CW - 1, CH - 1};
        }
        for (int i = 0; i < CW * CH; i++) {
            fb[i] = before[i] = (uint16_t)(50000 + rnd(1000));
        }
        const uint16_t FILL = 7;
        int k = fbs_comp_plan(&g, &win, L, n, ops, FBS_COMP_MAX_OPS);
        if (k < 0) {
            overflow++;
            continue;
        }
        runs++;
        for (int o = 0; o < k; o++) {
            const fbs_comp_op_t *op = &ops[o];
            int32_t w = op->dst.x2 - op->dst.x1 + 1, h = op->dst.y2 - op->dst.y1 + 1;
            if (op->layer >= 0 && (op->src.x2 - op->src.x1 + 1 != w || op->src.y2 - op->src.y1 + 1 != h)) {
                bad++;
                continue;
            }
            int32_t tpw = 0, tph;
            if (op->layer >= 0) {
                const fbs_geom_t tg = {L[op->layer].w, L[op->layer].h, rot};
                fbs_phys_size(&tg, &tpw, &tph);
            }
            for (int32_t y = 0; y < h; y++) {
                for (int32_t x = 0; x < w; x++) {
                    fb[(op->dst.y1 + y) * pw + op->dst.x1 + x] =
                        op->layer < 0 ? FILL : tex_p[op->layer][(op->src.y1 + y) * tpw + op->src.x1 + x];
                }
            }
        }
        for (int32_t y = 0; y < CH; y++) {
            for (int32_t x = 0; x < CW; x++) {
                int32_t px, py;
                fbs_map_point(&g, x, y, &px, &py);
                uint16_t got = fb[py * pw + px];
                bool in = x >= win.x1 && x <= win.x2 && y >= win.y1 && y <= win.y2;
                if (!in) {
                    outside += got != before[py * pw + px];
                    continue;
                }
                uint16_t want = FILL;
                for (int i = 0; i < n; i++) {
                    if (x >= L[i].x && x < L[i].x + L[i].w && y >= L[i].y && y < L[i].y + L[i].h) {
                        want = tex_l[i][(y - L[i].y) * L[i].w + (x - L[i].x)];
                        break;
                    }
                }
                bad += got != want;
            }
        }
    }
    printf("  合成层：%d 次随机摆放（4 种转角），错像素 %d，写到窗口外 %d，操作数超限 %d\n", runs, bad, outside,
           overflow);
    FCHECK(runs > 3500 && bad == 0 && outside == 0);

    /* 换页的典型情形：两页上下相接，各一块拷贝，没有填底色 */
    const fbs_geom_t g = {1280, 720, 90};
    const fbs_rect_t win = {112, 0, 1279, 719};
    const fbs_comp_layer_t two[2] = {{1168, 720, 112, -300}, {1168, 720, 112, 420}};
    int k = fbs_comp_plan(&g, &win, two, 2, ops, FBS_COMP_MAX_OPS);
    FCHECK(k == 2 && ops[0].layer == 1 && ops[1].layer == 0);
    int64_t px = 0;
    for (int i = 0; i < k; i++) {
        px += (int64_t)(ops[i].dst.x2 - ops[i].dst.x1 + 1) * (ops[i].dst.y2 - ops[i].dst.y1 + 1);
    }
    FCHECK(px == 1168 * 720);
}

void test_fbswap(int *checks, int *fails)
{
    s_checks = s_fails = 0;
    test_rects();
    test_mapping();
    test_swap_sim();
    test_steady_animation();
    test_comp();
    *checks += s_checks;
    *fails += s_fails;
}
