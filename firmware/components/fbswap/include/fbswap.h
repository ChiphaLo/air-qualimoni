/* 横屏界面 → 竖屏面板：多帧缓冲换页的记账（纯 C，不依赖芯片和 LVGL，主机上可单测）。
 *
 * 面板原生是 720×1280 竖屏，界面按 1280×720 横屏绘制。LVGL 每画完一块（局部刷新），
 * 由 PPA 把这块旋转 90° 写进"后台"帧缓冲；一帧画完后把整块后台缓冲交给 DSI 去扫描（换页）。
 * 换页只在帧消隐时生效，正在扫描的缓冲从不被写，所以不会撕裂。
 *
 * 难点在于后台缓冲是几帧以前的旧画面：这期间别的缓冲上改过的地方它都没有。
 * 本模块为每块缓冲记下"缺了哪些区域"，开画前从最新的一帧把这些区域补拷过来
 * （本帧反正要重画的部分不拷），画完后把本帧画过的区域记到其余缓冲的欠账里。
 *
 * 坐标约定：矩形用闭区间 [x1, x2] × [y1, y2]；"逻辑"指横屏界面坐标，"物理"指竖屏帧缓冲坐标。 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FBS_MAX_FB 3
#define FBS_MAX_RECTS 32

typedef struct {
    int32_t x1, y1, x2, y2;
} fbs_rect_t;

typedef struct {
    fbs_rect_t r[FBS_MAX_RECTS];
    int n;
} fbs_list_t;

/* 列表满了以后怎么办：
 *   FBS_GROW   合并成外接矩形（结果只会变大）——用于"欠账"和"已画"，多拷一点无害
 *   FBS_SHRINK 丢掉新来的矩形（结果只会变小）——用于"本帧会重画"，少算一点只是多拷 */
typedef enum { FBS_GROW, FBS_SHRINK } fbs_overflow_t;

void fbs_list_clear(fbs_list_t *l);
void fbs_list_add(fbs_list_t *l, const fbs_rect_t *r, fbs_overflow_t mode);
int64_t fbs_list_area(const fbs_list_t *l); /* 各矩形面积之和（列表内矩形互不包含，但可能重叠） */
/* a − b，最多 4 块，返回块数 */
int fbs_rect_subtract(const fbs_rect_t *a, const fbs_rect_t *b, fbs_rect_t out[4]);
/* out = a − sub。放不下时退回 out = a（只会多不会少） */
void fbs_list_subtract(fbs_list_t *out, const fbs_list_t *a, const fbs_list_t *sub);

/* 几何：逻辑尺寸 w×h，rot 为逆时针旋转角（0/90/180/270，与 PPA 的约定一致） */
typedef struct {
    int32_t w, h;
    int rot;
} fbs_geom_t;

void fbs_phys_size(const fbs_geom_t *g, int32_t *pw, int32_t *ph);
void fbs_map_point(const fbs_geom_t *g, int32_t x, int32_t y, int32_t *px, int32_t *py);
void fbs_map_rect(const fbs_geom_t *g, const fbs_rect_t *in, fbs_rect_t *out);
/* 触摸：物理坐标 → 逻辑坐标 */
void fbs_unmap_point(const fbs_geom_t *g, int32_t px, int32_t py, int32_t *x, int32_t *y);

/* 换页状态。scan/queued 会被帧中断改动，调用方负责临界区（见各函数说明）。 */
typedef struct {
    fbs_geom_t g;
    int n_fb;
    int scan;   /* 正在被扫描 */
    int queued; /* 已交出、等帧消隐生效；-1 = 无 */
    int latest; /* 最新的完整画面 */
    int back;   /* 正在画；-1 = 不在一帧里 */
    fbs_list_t miss[FBS_MAX_FB];
    fbs_list_t dirty; /* 自上次开画以来作废的区域（LVGL 的 INVALIDATE_AREA） */
    fbs_list_t drawn; /* 本帧实际画过的区域（每次 flush 的块） */
    uint32_t frames, waits;
    int64_t copied_px, drawn_px;
} fbs_t;

void fbs_init(fbs_t *s, const fbs_geom_t *g, int n_fb); /* 初始时所有缓冲内容相同，0 号在扫描 */
/* 选一块可以画的缓冲（不在扫描、不在排队）；没有则返回 -1，需等下一次帧消隐。读 scan/queued，须在临界区内调用 */
int fbs_pick_back(const fbs_t *s);
/* LVGL 的 INVALIDATE_AREA；开画（fbs_begin）到换页（fbs_present）之间收到的不算 */
void fbs_note_invalid(fbs_t *s, const fbs_rect_t *r);
/* 开始一帧：b 来自 fbs_pick_back。copies 得到需要先从 latest 拷到 b 的逻辑区域 */
void fbs_begin(fbs_t *s, int b, fbs_list_t *copies);
void fbs_note_drawn(fbs_t *s, const fbs_rect_t *r);
/* 本帧画完并已把 back 交给面板之后调用（先交面板、后改状态，帧中断夹在中间也只会多等一帧）。
 * 改 queued，须在临界区内调用 */
void fbs_present(fbs_t *s);
/* 帧中断：面板已切到排队的那块 */
void fbs_latched(fbs_t *s);

/* ── 合成层 ──
 * 整屏过渡（换页、拖动翻页、面板滑入滑出）时不经过 LVGL 渲染，也不逐帧旋转：几张"纹理"按位置叠起来，
 * 由 PPA 直接按块拷进帧缓冲。每张纹理是界面上一块 w×h 横屏区域的图像，按面板原生方向存放
 * （几何 {w, h, rot}，与屏幕同一个转角），所以纹理里的任一矩形和屏幕上对应的矩形只差一个平移。
 *
 * fbs_comp_plan 把一帧拆成若干块矩形操作，按执行顺序排好：先填底色（窗口里没有纹理盖住的地方），
 * 再从最下层到最上层逐层拷贝，被上层挡住的部分不拷。即使中间某个列表放不下而多拷了一些，
 * 按这个顺序画出来的结果仍然正确。 */
#define FBS_COMP_MAX_LAYERS 3
#define FBS_COMP_MAX_OPS 32

typedef struct {
    int32_t w, h; /* 纹理的横屏尺寸 */
    int32_t x, y; /* 纹理左上角在界面上的位置，可以部分在屏幕外 */
} fbs_comp_layer_t;

typedef struct {
    int layer;       /* 第几层（0 为最上层）；-1 = 填底色 */
    fbs_rect_t ldst; /* 目标，逻辑坐标 */
    fbs_rect_t dst;  /* 目标，帧缓冲物理坐标 */
    fbs_rect_t src;  /* 来源，纹理内的物理坐标（填底色时无意义） */
} fbs_comp_op_t;

/* win：合成窗口（逻辑坐标，超出屏幕的部分自动裁掉）；layers[0] 在最上。返回操作数，max 不够时返回 -1 */
int fbs_comp_plan(const fbs_geom_t *g, const fbs_rect_t *win, const fbs_comp_layer_t *layers, int n,
                  fbs_comp_op_t *ops, int max);

#ifdef __cplusplus
}
#endif
