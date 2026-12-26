/* 截图模式：模拟真机的显示链路 + 脚本驱动的"手指"。
 *
 * 显示链路与固件 board_display.c 相同：LVGL 按 1280×720 横屏局部刷新（两块 80 行的绘制缓冲），
 * 每块旋转 90° 写进竖屏 720×1280 的后台帧缓冲（真机用 PPA，这里用软件），一帧画完后换页；
  * 换页按 56 Hz 的帧消隐生效。多帧缓冲的补拷记账用的就是固件里的 fbswap.c。
 * 每次换页后把交出的帧缓冲反向旋转，与"所有刷新块直接拼出的参考画面"逐像素比对，
 * 并检查从不写正在扫描或排队的缓冲——也就是验证真机上不会撕裂、不会缺块。
 * 合成层（ui_comp_*）也按固件的规则实现：纹理按面板原生方向存放，每帧按 fbs_comp_plan 拷进帧缓冲；
 * 纹理另存一份横屏原图，同步拼进参考画面，所以合成出来的每一帧也逐像素比对过。
 *
 * 截图取自最新一帧的帧缓冲（反向旋转回横屏），同时检查触摸逻辑（点卡片跳转、拖动翻页、图上拖动不翻页、
 * 息屏后第一下只唤醒……）。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir((p), 0775)
#endif

#include "am_ui.h"
#include "fake_bus.h"
#include "fbswap.h"
#include "sim.h"
#include "ui_backend.h"
#include "ui_internal.h"

#define W 1280
#define H 720
#define ROT 90
#define DRAW_LINES 80
#define VSYNC_US 17864 /* (720+42+8+42)×(1280+12+4+24) / 60 MHz */

static uint16_t s_draw[2][W * DRAW_LINES];
static uint16_t s_fb[FBS_MAX_FB][W * H]; /* 竖屏 720×1280 */
static uint16_t s_ref[W * H];            /* 参考画面：每个刷新块直接按横屏坐标拼上去 */
static fbs_t s_fbs;
static int s_panel_cur; /* DSI 驱动里的 cur_fb_index：下一次帧消隐时开始扫描这块 */
static int s_hw_scan;   /* 正在扫描的缓冲 */
static int64_t s_vsync_acc;
static struct {
    uint32_t frames, mismatch, bad_write, waits, vsyncs;
    int64_t copied_px, drawn_px;
} s_pipe;

static struct {
    int32_t x, y;
    bool down;
} s_touch;
static const char *s_dir;
static int s_fail, s_checks;

/* ── 合成层 ── */
struct ui_tex {
    fbs_geom_t g;
    int32_t pw, ph;
    uint16_t *nat;  /* 面板原生方向（与固件一致） */
    uint16_t *land; /* 横屏原图（只用来更新参考画面） */
};

static bool s_active, s_comp_enabled = true;
static struct {
    bool on;
    fbs_rect_t win;
    int n;
    ui_tex_t *tex[FBS_COMP_MAX_LAYERS];
    fbs_comp_layer_t l[FBS_COMP_MAX_LAYERS];
    uint16_t fill;
} s_comp;

#define CHECK(c)                                        \
    do {                                                \
        s_checks++;                                     \
        if (!(c)) {                                     \
            s_fail++;                                   \
            printf("  FAIL 第 %d 行: %s\n", __LINE__, #c); \
        }                                               \
    } while (0)

/* ── 模拟面板 ── */
static void vsync(void)
{
    s_hw_scan = s_panel_cur;
    fbs_latched(&s_fbs);
    s_pipe.vsyncs++;
}

static void write_check(int b)
{
    if (s_fbs.n_fb > 1 && (b == s_hw_scan || b == s_fbs.queued)) {
        s_pipe.bad_write++;
    }
}

/* 把一块已画好的逻辑矩形 r（来自绘制缓冲 src，src 覆盖 area）写进参考画面和后台帧缓冲 b */
static void put_part(int b, const lv_area_t *area, const uint16_t *src, const fbs_rect_t *r)
{
    int32_t w = lv_area_get_width(area);
    fbs_note_drawn(&s_fbs, r);
    for (int32_t y = r->y1; y <= r->y2; y++) {
        const uint16_t *row = &src[(y - area->y1) * w];
        memcpy(&s_ref[y * W + r->x1], &row[r->x1 - area->x1], (size_t)(r->x2 - r->x1 + 1) * 2);
        for (int32_t x = r->x1; x <= r->x2; x++) {
            s_fb[b][(W - 1 - x) * H + y] = row[x - area->x1];
        }
    }
}

static void comp_draw(int b)
{
    fbs_comp_op_t ops[FBS_COMP_MAX_OPS];
    int k = fbs_comp_plan(&s_fbs.g, &s_comp.win, s_comp.l, s_comp.n, ops, FBS_COMP_MAX_OPS);
    if (k < 0) {
        s_fail++;
        printf("  FAIL 合成操作数超限\n");
        k = 0;
    }
    write_check(b);
    for (int i = 0; i < k; i++) {
        const fbs_comp_op_t *op = &ops[i];
        const fbs_rect_t *d = &op->dst, *l = &op->ldst;
        int32_t dw = d->x2 - d->x1 + 1;
        if (op->layer < 0) {
            for (int32_t y = d->y1; y <= d->y2; y++) {
                for (int32_t x = 0; x < dw; x++) {
                    s_fb[b][y * H + d->x1 + x] = s_comp.fill;
                }
            }
            for (int32_t y = l->y1; y <= l->y2; y++) {
                for (int32_t x = l->x1; x <= l->x2; x++) {
                    s_ref[y * W + x] = s_comp.fill;
                }
            }
            continue;
        }
        const ui_tex_t *t = s_comp.tex[op->layer];
        const fbs_comp_layer_t *L = &s_comp.l[op->layer];
        for (int32_t y = 0; y <= d->y2 - d->y1; y++) {
            memcpy(&s_fb[b][(d->y1 + y) * H + d->x1], &t->nat[(op->src.y1 + y) * t->pw + op->src.x1], (size_t)dw * 2);
        }
        for (int32_t y = l->y1; y <= l->y2; y++) {
            memcpy(&s_ref[y * W + l->x1], &t->land[(y - L->y) * t->g.w + (l->x1 - L->x)], (size_t)(l->x2 - l->x1 + 1) * 2);
        }
    }
    fbs_note_drawn(&s_fbs, &s_comp.win);
}

static void disp_event_cb(lv_event_t *e)
{
    int64_t t0 = ui_backend_time_us();
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_INVALIDATE_AREA) {
        lv_area_t *a = lv_event_get_param(e);
        if (s_comp.on) { /* 与固件相同：合成窗口里的作废不让 LVGL 画，完全在窗口里的缩成 1 个像素 */
            const fbs_rect_t r0 = {a->x1, a->y1, a->x2, a->y2};
            fbs_rect_t part[4];
            int n = fbs_rect_subtract(&r0, &s_comp.win, part);
            if (n == 0) {
                *a = (lv_area_t){s_comp.win.x1, s_comp.win.y1, s_comp.win.x1, s_comp.win.y1};
            } else if (n == 1) {
                *a = (lv_area_t){part[0].x1, part[0].y1, part[0].x2, part[0].y2};
            }
        }
        fbs_rect_t r = {a->x1, a->y1, a->x2, a->y2};
        fbs_note_invalid(&s_fbs, &r);
        return;
    }
    if (code == LV_EVENT_RENDER_START) {
        int b = fbs_pick_back(&s_fbs);
        while (b < 0) { /* 真机上 LVGL 任务在这里等下一次帧消隐 */
            vsync();
            s_pipe.waits++;
            b = fbs_pick_back(&s_fbs);
        }
        write_check(b);
        int src = s_fbs.latest;
        fbs_list_t copies;
        if (s_comp.on) {
            fbs_note_invalid(&s_fbs, &s_comp.win); /* 与固件相同：窗口整块由合成重画 */
        }
        fbs_begin(&s_fbs, b, &copies);
        for (int i = 0; i < copies.n; i++) {
            fbs_rect_t p;
            fbs_map_rect(&s_fbs.g, &copies.r[i], &p);
            for (int32_t y = p.y1; y <= p.y2; y++) {
                memcpy(&s_fb[b][y * H + p.x1], &s_fb[src][y * H + p.x1], (size_t)(p.x2 - p.x1 + 1) * 2);
            }
        }
    } else if (code == LV_EVENT_REFR_READY) {
        int b = s_fbs.back;
        if (b >= 0) {
            if (s_comp.on) {
                comp_draw(b);
            }
            s_panel_cur = b; /* esp_lcd_panel_draw_bitmap(帧缓冲 b) */
            fbs_present(&s_fbs);
            s_pipe.frames++;
            /* 交出去的这一帧必须与参考画面一致 */
            for (int32_t y = 0; y < H; y++) {
                const uint16_t *ref = &s_ref[y * W];
                bool bad = false;
                for (int32_t x = 0; x < W; x++) {
                    /* 逆时针 90°：(x, y) → (y, W-1-x) */
                    if (s_fb[b][(W - 1 - x) * H + y] != ref[x]) {
                        bad = true;
                        break;
                    }
                }
                if (bad) {
                    if (s_pipe.mismatch < 3 && getenv("AM_DBG")) {
                        int32_t x = 0;
                        while (x < W && s_fb[b][(W - 1 - x) * H + y] == ref[x]) {
                            x++;
                        }
                        printf("  [dbg] 帧 %u 不一致 @(%d,%d) b=%d drawn:", s_pipe.frames, (int)x, (int)y, b);
                        for (int k = 0; k < s_fbs.drawn.n; k++) {
                            printf(" (%d,%d)-(%d,%d)", (int)s_fbs.drawn.r[k].x1, (int)s_fbs.drawn.r[k].y1,
                                   (int)s_fbs.drawn.r[k].x2, (int)s_fbs.drawn.r[k].y2);
                        }
                        printf("\n");
                    }
                    s_pipe.mismatch++;
                    break;
                }
            }
        }
    }
    ui_perf_add_overhead(ui_backend_time_us() - t0);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    int64_t t0 = ui_backend_time_us();
    const uint16_t *src = (const uint16_t *)px;
    fbs_rect_t r = {area->x1, area->y1, area->x2, area->y2};
    int b = s_fbs.back;
    write_check(b);
    if (s_comp.on) { /* 合成窗口里 LVGL 画的不要（与固件相同） */
        fbs_rect_t part[4];
        int n = fbs_rect_subtract(&r, &s_comp.win, part);
        for (int i = 0; i < n; i++) {
            put_part(b, area, src, &part[i]);
        }
    } else {
        put_part(b, area, src, &r);
    }
    ui_perf_add_overhead(ui_backend_time_us() - t0);
    lv_display_flush_ready(disp);
}

static void read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point.x = s_touch.x;
    data->point.y = s_touch.y;
    data->state = s_touch.down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

lv_display_t *sim_shot_display_create(int n_fb)
{
    fbs_geom_t g = {W, H, ROT};
    fbs_init(&s_fbs, &g, n_fb);
    s_active = true;
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_draw[0], s_draw[1], sizeof(s_draw[0]), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_add_event_cb(disp, disp_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(disp, disp_event_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(disp, disp_event_cb, LV_EVENT_REFR_READY, NULL);
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, read_cb);
    return disp;
}

/* 最新一帧（横屏坐标） */
static uint16_t px_at(int32_t x, int32_t y)
{
    return s_fb[s_fbs.latest][(W - 1 - x) * H + y];
}

/* ── 合成层：ui_backend.h 的 ui_comp_*（只在本模式下可用；窗口模式返回 NULL，界面走图片） ── */
void sim_shot_set_comp(bool on)
{
    s_comp_enabled = on;
}

ui_tex_t *ui_comp_tex_new(int32_t w, int32_t h)
{
    if (!s_active || !s_comp_enabled || w <= 0 || h <= 0) {
        return NULL;
    }
    ui_tex_t *t = calloc(1, sizeof(*t));
    if (!t) {
        return NULL;
    }
    t->g = (fbs_geom_t){w, h, ROT};
    fbs_phys_size(&t->g, &t->pw, &t->ph);
    t->nat = calloc((size_t)w * h, 2);
    t->land = calloc((size_t)w * h, 2);
    if (!t->nat || !t->land) {
        free(t->nat);
        free(t->land);
        free(t);
        return NULL;
    }
    return t;
}

void ui_comp_tex_free(ui_tex_t *t)
{
    if (t) {
        for (int i = 0; i < s_comp.n; i++) {
            CHECK(s_comp.tex[i] != t || !s_comp.on);
        }
        free(t->nat);
        free(t->land);
        free(t);
    }
}

bool ui_comp_tex_grab(ui_tex_t *t, int32_t x, int32_t y)
{
    const fbs_rect_t r = {x, y, x + t->g.w - 1, y + t->g.h - 1};
    if (r.x1 < 0 || r.y1 < 0 || r.x2 >= W || r.y2 >= H) {
        return false;
    }
    fbs_rect_t p;
    fbs_map_rect(&s_fbs.g, &r, &p);
    const uint16_t *fb = s_fb[s_fbs.latest];
    for (int32_t i = 0; i < t->ph; i++) {
        memcpy(&t->nat[i * t->pw], &fb[(p.y1 + i) * H + p.x1], (size_t)t->pw * 2);
    }
    for (int32_t i = 0; i < t->g.h; i++) {
        memcpy(&t->land[i * t->g.w], &s_ref[(y + i) * W + x], (size_t)t->g.w * 2);
    }
    return true;
}

bool ui_comp_tex_load(ui_tex_t *t, const lv_draw_buf_t *img)
{
    if ((int32_t)img->header.w != t->g.w || (int32_t)img->header.h != t->g.h) {
        return false;
    }
    for (int32_t y = 0; y < t->g.h; y++) {
        const uint16_t *row = (const uint16_t *)(img->data + (size_t)y * img->header.stride);
        memcpy(&t->land[y * t->g.w], row, (size_t)t->g.w * 2);
        for (int32_t x = 0; x < t->g.w; x++) {
            int32_t px, py;
            fbs_map_point(&t->g, x, y, &px, &py);
            t->nat[py * t->pw + px] = row[x];
        }
    }
    return true;
}

void ui_comp_set(const lv_area_t *win, const ui_comp_layer_t *layers, int n, lv_color_t fill)
{
    if (!win || n <= 0) {
        s_comp.on = false;
        s_comp.n = 0;
        return;
    }
    n = n > FBS_COMP_MAX_LAYERS ? FBS_COMP_MAX_LAYERS : n;
    s_comp.win = (fbs_rect_t){LV_MAX(win->x1, 0), LV_MAX(win->y1, 0), LV_MIN(win->x2, W - 1), LV_MIN(win->y2, H - 1)};
    for (int i = 0; i < n; i++) {
        s_comp.tex[i] = layers[i].tex;
        s_comp.l[i] = (fbs_comp_layer_t){layers[i].tex->g.w, layers[i].tex->g.h, layers[i].x, layers[i].y};
    }
    s_comp.n = n;
    s_comp.fill = lv_color_to_u16(fill);
    s_comp.on = true;
}

/* ── 脚本原语 ── */
static void run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 4) {
        sim_time_advance(4);
        s_vsync_acc += 4000;
        while (s_vsync_acc >= VSYNC_US) {
            s_vsync_acc -= VSYNC_US;
            vsync();
        }
        lv_timer_handler();
        sim_backend_poll();
    }
}

static void shot(const char *name)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/%s.bmp", s_dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        printf("无法写入 %s\n", path);
        s_fail++;
        return;
    }
    const uint32_t row = W * 3, size = 54 + row * H;
    uint8_t hdr[54] = {'B', 'M'};
    hdr[2] = (uint8_t)size;
    hdr[3] = (uint8_t)(size >> 8);
    hdr[4] = (uint8_t)(size >> 16);
    hdr[5] = (uint8_t)(size >> 24);
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = (uint8_t)W;
    hdr[19] = (uint8_t)(W >> 8);
    hdr[22] = (uint8_t)H;
    hdr[23] = (uint8_t)(H >> 8);
    hdr[26] = 1;
    hdr[28] = 24;
    fwrite(hdr, 1, sizeof(hdr), f);
    static uint8_t line[W * 3];
    for (int y = H - 1; y >= 0; y--) {
        for (int x = 0; x < W; x++) {
            uint16_t c = px_at(x, y);
            uint8_t r = (uint8_t)(c >> 11), g = (uint8_t)((c >> 5) & 0x3F), b = (uint8_t)(c & 0x1F);
            line[x * 3] = (uint8_t)((b << 3) | (b >> 2));
            line[x * 3 + 1] = (uint8_t)((g << 2) | (g >> 4));
            line[x * 3 + 2] = (uint8_t)((r << 3) | (r >> 2));
        }
        fwrite(line, 1, sizeof(line), f);
    }
    fclose(f);
    printf("  截图 %s.bmp\n", name);
}

static void tap(int32_t x, int32_t y)
{
    s_touch.x = x;
    s_touch.y = y;
    s_touch.down = true;
    run(90);
    s_touch.down = false;
    run(60);
}

static void drag(int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t ms, bool release)
{
    s_touch.x = x1;
    s_touch.y = y1;
    s_touch.down = true;
    run(40);
    const int steps = (int)(ms / 16);
    for (int i = 1; i <= steps; i++) {
        s_touch.x = x1 + (x2 - x1) * i / steps;
        s_touch.y = y1 + (y2 - y1) * i / steps;
        run(16);
    }
    if (release) {
        s_touch.down = false;
        run(40);
    }
}

static bool on_screen(const lv_obj_t *o)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int32_t cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
    if (cx < 0 || cx >= W || cy < 0 || cy >= H) {
        return false;
    }
    for (const lv_obj_t *p = o; p; p = lv_obj_get_parent(p)) {
        if (lv_obj_has_flag(p, LV_OBJ_FLAG_HIDDEN)) {
            return false;
        }
    }
    return true;
}

/* 最上层的面板（面板建在屏幕上，带 UI_FLAG_SHEET）；没有返回 NULL */
static lv_obj_t *top_sheet(void)
{
    lv_obj_t *scr = lv_screen_active();
    for (int32_t i = (int32_t)lv_obj_get_child_count(scr) - 1; i >= 0; i--) {
        lv_obj_t *o = lv_obj_get_child(scr, i);
        if (lv_obj_has_flag(o, UI_FLAG_SHEET)) {
            return o;
        }
    }
    return NULL;
}

static bool sheet_open(void)
{
    return top_sheet() != NULL;
}

/* 在可见区域里找文字完全相同的标签；nth 从 0 起 */
static lv_obj_t *find_label_in(lv_obj_t *root, const char *text, int *nth)
{
    if (lv_obj_check_type(root, &lv_label_class) && strcmp(lv_label_get_text(root), text) == 0 && on_screen(root)) {
        if ((*nth)-- == 0) {
            return root;
        }
    }
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *r = find_label_in(lv_obj_get_child(root, (int32_t)i), text, nth);
        if (r) {
            return r;
        }
    }
    return NULL;
}

/* 面板打开时只在面板里找（下面的页面被盖住了） */
static lv_obj_t *find_label(const char *text, int nth)
{
    int k = nth;
    lv_obj_t *o = find_label_in(lv_layer_top(), text, &k);
    if (o) {
        return o;
    }
    lv_obj_t *sh = top_sheet();
    return find_label_in(sh ? sh : lv_screen_active(), text, &k);
}

static lv_obj_t *find_class(lv_obj_t *root, const lv_obj_class_t *cls)
{
    if (lv_obj_check_type(root, cls) && on_screen(root)) {
        return root;
    }
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *r = find_class(lv_obj_get_child(root, (int32_t)i), cls);
        if (r) {
            return r;
        }
    }
    return NULL;
}

/* 在面板里找以 prefix 开头的标签（带倒计时之类会变的文字） */
static lv_obj_t *find_prefix_in(lv_obj_t *root, const char *prefix)
{
    if (lv_obj_check_type(root, &lv_label_class) && strncmp(lv_label_get_text(root), prefix, strlen(prefix)) == 0 &&
        on_screen(root)) {
        return root;
    }
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *r = find_prefix_in(lv_obj_get_child(root, (int32_t)i), prefix);
        if (r) {
            return r;
        }
    }
    return NULL;
}

static bool tap_label(const char *text, int nth)
{
    lv_obj_t *o = find_label(text, nth);
    if (!o) {
        printf("  找不到文字 \"%s\"\n", text);
        return false;
    }
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
    return true;
}

/* 点分段控件的第 idx 段（共 n 段） */
static void tap_segment(lv_obj_t *seg, int idx, int n)
{
    lv_area_t a;
    lv_obj_get_coords(seg, &a);
    tap(a.x1 + (a.x2 - a.x1) * (2 * idx + 1) / (2 * n), (a.y1 + a.y2) / 2);
}

/* 第一段文字为 first 的分段控件 */
static lv_obj_t *find_seg(lv_obj_t *root, const char *first)
{
    if (lv_obj_check_type(root, &lv_buttonmatrix_class) && on_screen(root) &&
        strcmp(lv_buttonmatrix_get_button_text(root, 0), first) == 0) {
        return root;
    }
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *r = find_seg(lv_obj_get_child(root, (int32_t)i), first);
        if (r) {
            return r;
        }
    }
    return NULL;
}

/* 内容区左上角的留白处是不是浅色 */
static bool bg_is_light(void)
{
    uint16_t c = px_at(UI_RAIL_W + 6, H - 6);
    return (c >> 11) > 20 && ((c >> 5) & 0x3F) > 40;
}

/* 当前页的竖向拖动：dy < 0 往上推（去下一页） */
static void swipe(int dy)
{
    drag(700, dy < 0 ? 560 : 160, 700, dy < 0 ? 160 : 560, 220, true);
}

static void pipeline_report(void)
{
    printf("显示链路：%u 帧，%u 次帧消隐，等帧消隐 %u 次；平均每帧重画 %lld px、补拷 %lld px；"
           "与参考画面不一致 %u 帧，写到正在扫描/排队的缓冲 %u 次\n",
           s_pipe.frames, s_pipe.vsyncs, s_fbs.waits + s_pipe.waits,
           s_fbs.frames ? (long long)(s_fbs.drawn_px / s_fbs.frames) : 0LL,
           s_fbs.frames ? (long long)(s_fbs.copied_px / s_fbs.frames) : 0LL, s_pipe.mismatch, s_pipe.bad_write);
}

/* 页面里每个控件都必须落在页面范围内：横屏版面不允许任何内容需要滚动才能看到 */
static int count_overflow(lv_obj_t *root, const lv_area_t *bound)
{
    int bad = 0;
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(root, (int32_t)i);
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        lv_area_t a;
        lv_obj_get_coords(c, &a);
        if (a.x1 < bound->x1 || a.y1 < bound->y1 || a.x2 > bound->x2 || a.y2 > bound->y2) {
            if (bad == 0 && lv_obj_check_type(c, &lv_label_class)) {
                printf("  超出: \"%s\" (%d,%d)-(%d,%d)\n", lv_label_get_text(c), (int)a.x1, (int)a.y1, (int)a.x2,
                       (int)a.y2);
            } else if (bad == 0) {
                printf("  超出: 对象 (%d,%d)-(%d,%d)\n", (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2);
            }
            bad++;
        }
        bad += count_overflow(c, bound);
    }
    return bad;
}

static lv_obj_t *pager(void)
{
    /* 屏幕的子对象里，有 4 个子对象、竖向滚动的那个 */
    lv_obj_t *scr = lv_screen_active();
    for (uint32_t i = 0; i < lv_obj_get_child_count(scr); i++) {
        lv_obj_t *o = lv_obj_get_child(scr, (int32_t)i);
        if (lv_obj_get_child_count(o) == AM_UI_PAGE_COUNT && lv_obj_get_scroll_dir(o) == LV_DIR_VER) {
            return o;
        }
    }
    return NULL;
}

static void check_layout(const char *what)
{
    lv_obj_t *pg = pager();
    CHECK(pg != NULL);
    if (!pg) {
        return;
    }
    lv_obj_update_layout(lv_screen_active());
    for (int i = 0; i < AM_UI_PAGE_COUNT; i++) {
        lv_obj_t *page = lv_obj_get_child(pg, i);
        lv_area_t a;
        lv_obj_get_coords(page, &a);
        int bad = count_overflow(page, &a);
        if (bad) {
            printf("  %s 第 %d 页有 %d 个对象超出页面\n", what, i, bad);
        }
        CHECK(bad == 0);
        CHECK(lv_obj_get_width(page) == UI_PAGE_W && lv_obj_get_height(page) == UI_PAGE_H);
    }
}

static void perf_report(void)
{
    const ui_perf_session_t *s;
    int n = ui_perf_sessions(&s);
    printf("过渡（PC 上的渲染耗时，不含模拟面板）：\n");
    for (int i = 0; i < n; i++) {
        if (s[i].frames == 0) {
            continue;
        }
        printf("  %-10s %3u 帧  每帧旋转 %7lld px  合成 %7lld px  每帧渲染 %5.2f ms（最长 %5.2f）  截图 %5.2f ms\n",
               s[i].name, s[i].frames, (long long)(s[i].px_sum / s[i].frames),
               (long long)(s[i].comp_sum / s[i].frames), s[i].render_sum / 1000.0 / s[i].frames,
               s[i].render_max / 1000.0, s[i].prep_us / 1000.0);
    }
}

int sim_shot_run(const char *out_dir)
{
    s_dir = out_dir;
    make_dir(out_dir);
    ui_status_t st;
    am_settings_t cfg;

    printf("首页\n");
    run(1500);
    CHECK(am_ui_current_page() == AM_UI_PAGE_HOME);
    CHECK(sim_backend_backlight() == 70); /* 开机背光渐亮到设定值 */
    check_layout("深色");
    shot("01_home");

    printf("点卡片 → 趋势（截图换页）\n");
    CHECK(tap_label("ppm", 0));
    run(40);
    CHECK(ui_fx_busy());
    shot("02_page_slide");
    run(700);
    CHECK(!ui_fx_busy());
    CHECK(am_ui_current_page() == AM_UI_PAGE_TREND);
    shot("03_trend_co2_1h");

    lv_obj_t *seg = find_seg(lv_screen_active(), "1 小时");
    CHECK(seg != NULL);
    if (seg) {
        tap_segment(seg, 2, 3);
        run(600);
        CHECK(lv_buttonmatrix_get_selected_button(seg) == 2);
        shot("04_trend_co2_24h");
    }

    printf("图上横向拖动 → 游标，不翻页\n");
    lv_obj_t *chart = find_class(lv_screen_active(), &lv_chart_class);
    CHECK(chart != NULL);
    if (chart) {
        lv_area_t a;
        lv_obj_get_coords(chart, &a);
        int32_t cy = (a.y1 + a.y2) / 2;
        drag(a.x1 + 160, cy, a.x1 + 620, cy, 400, false);
        CHECK(am_ui_current_page() == AM_UI_PAGE_TREND);
        CHECK(!ui_fx_drag_active());
        CHECK(find_label("现在", 0) != NULL);
        shot("05_trend_cursor");
        s_touch.down = false;
        run(200);
        CHECK(am_ui_current_page() == AM_UI_PAGE_TREND);
    }
    CHECK(tap_label("温度", 0));
    run(500);
    shot("06_trend_temp_24h");

    printf("竖向拖动翻页（截图跟手）\n");
    drag(700, 560, 700, 300, 200, false);
    CHECK(ui_fx_drag_active());
    shot("07_drag_follow");
    s_touch.y = 160;
    run(32);
    s_touch.down = false;
    run(800);
    CHECK(!ui_fx_drag_active());
    CHECK(!ui_fx_busy());
    CHECK(am_ui_current_page() == AM_UI_PAGE_DEVICE);
    shot("08_device");
    swipe(-1);
    run(800);
    CHECK(am_ui_current_page() == AM_UI_PAGE_SETTINGS);
    shot("09_settings");
    swipe(+1);
    run(800);
    CHECK(am_ui_current_page() == AM_UI_PAGE_DEVICE);
    drag(700, 400, 700, 340, 120, true); /* 拖得太短：弹回原页 */
    run(800);
    CHECK(am_ui_current_page() == AM_UI_PAGE_DEVICE);
    CHECK(!ui_fx_drag_active());
    CHECK(tap_label("设置", 0));
    run(700);
    CHECK(am_ui_current_page() == AM_UI_PAGE_SETTINGS);

    printf("设置项\n");
    CHECK(tap_label(LV_SYMBOL_PLUS, 0));
    CHECK(tap_label(LV_SYMBOL_PLUS, 0));
    CHECK(tap_label(LV_SYMBOL_MINUS, 1));
    CHECK(tap_label(LV_SYMBOL_PLUS, 1));
    CHECK(tap_label(LV_SYMBOL_PLUS, 1));
    run(1200);
    ui_backend_get_settings(&cfg);
    CHECK(cfg.temp_offset_centi == 20);
    CHECK(cfg.altitude_m == 100);
    lv_obj_t *sw = find_class(lv_screen_active(), &lv_switch_class);
    CHECK(sw != NULL);
    if (sw) {
        lv_area_t a;
        lv_obj_get_coords(sw, &a);
        tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
        run(300);
        ui_backend_get_settings(&cfg);
        CHECK(!cfg.upload_en);
        tap((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
        run(300);
        ui_backend_get_settings(&cfg);
        CHECK(cfg.upload_en);
    }
    lv_obj_t *slider = find_class(lv_screen_active(), &lv_slider_class);
    CHECK(slider != NULL);
    if (slider) {
        lv_area_t a;
        lv_obj_get_coords(slider, &a);
        int32_t cy = (a.y1 + a.y2) / 2;
        drag(a.x1 + (a.x2 - a.x1) * 2 / 3, cy, a.x1 + 30, cy, 300, true);
        run(300);
        ui_backend_get_settings(&cfg);
        CHECK(cfg.brightness < 30);
        CHECK(sim_backend_backlight() == cfg.brightness);
        CHECK(am_ui_current_page() == AM_UI_PAGE_SETTINGS); /* 拖滑条不翻页 */
        drag(a.x1 + 30, cy, a.x2 - 60, cy, 300, true);
        run(300);
        ui_backend_get_settings(&cfg);
        CHECK(cfg.brightness > 70);
    }
    CHECK(tap_label("开始", 0));
    run(2500);
    CHECK(g_fake.sps_fan_clean_count == 1);
    CHECK(find_label("清洁中", 0) != NULL);
    shot("10_settings_changed");

    printf("Wi-Fi\n");
    CHECK(tap_label("Wi-Fi", 0));
    run(160);
    CHECK(ui_fx_busy());
    shot("11_sheet_slide_in");
    run(500);
    CHECK(sheet_open());
    CHECK(!ui_fx_busy());
    shot("12_wifi_scanning");
    run(1500);
    CHECK(find_label("Guest", 0) != NULL);
    shot("13_wifi_list");
    CHECK(tap_label("客厅小米路由", 0));
    run(700);
    lv_obj_t *ta = top_sheet() ? find_class(top_sheet(), &lv_textarea_class) : NULL;
    lv_obj_t *kb = top_sheet() ? find_class(top_sheet(), &lv_keyboard_class) : NULL;
    CHECK(ta && kb);
    if (ta && kb) {
        lv_textarea_add_text(ta, "mi-router-2026");
        run(100);
        shot("14_wifi_password");
        lv_obj_send_event(kb, LV_EVENT_READY, NULL);
        run(600);
        shot("15_toast");
        ui_backend_get_status(&st);
        CHECK(st.wifi == UI_WIFI_CONNECTING);
        run(3000);
        ui_backend_get_status(&st);
        CHECK(st.wifi == UI_WIFI_CONNECTED && strcmp(st.ssid, "客厅小米路由") == 0);
        CHECK(!sheet_open());
    }
    /* 开放网络：点一下直接连 */
    CHECK(tap_label("Wi-Fi", 0));
    run(2200);
    CHECK(tap_label("Guest", 0));
    run(4000);
    ui_backend_get_status(&st);
    CHECK(st.wifi == UI_WIFI_CONNECTED && strcmp(st.ssid, "Guest") == 0);
    CHECK(!sheet_open());
    /* 面板右上角的关闭按钮 */
    CHECK(tap_label("Wi-Fi", 0));
    run(800);
    CHECK(sheet_open());
    CHECK(tap_label(LV_SYMBOL_CLOSE, 0));
    run(160);
    CHECK(ui_fx_busy());
    shot("16_sheet_slide_out");
    run(700);
    CHECK(!sheet_open());
    CHECK(!ui_fx_busy());

    printf("文本输入\n");
    CHECK(tap_label("服务器", 0));
    run(700);
    shot("17_text_input");
    kb = top_sheet() ? find_class(top_sheet(), &lv_keyboard_class) : NULL;
    CHECK(kb != NULL);
    if (kb) {
        lv_obj_send_event(kb, LV_EVENT_CANCEL, NULL);
        run(800);
        CHECK(!sheet_open());
    }

    printf("空气变差\n");
    CHECK(tap_label("首页", 0));
    run(700);
    CHECK(am_ui_current_page() == AM_UI_PAGE_HOME);
    sim_backend_set_air(2);
    run(9000);
    shot("18_home_poor");
    sim_backend_set_air(3);
    run(7000);
    shot("19_home_bad");
    CHECK(find_label("很差", 0) != NULL);
    /* 点质量环 → 最差那一项的趋势 */
    ui_backend_get_status(&st);
    am_metric_t worst = AM_M_COUNT, shown;
    int range_idx;
    am_level_overall(&st.app.values, &worst);
    tap(UI_RAIL_W + UI_PAD + 200, H / 2);
    run(800);
    CHECK(am_ui_current_page() == AM_UI_PAGE_TREND);
    ui_trend_current(&shown, &range_idx);
    CHECK(shown == worst);
    shot("19_trend_worst");
    CHECK(tap_label("首页", 0));
    run(700);
    sim_backend_set_air(0);
    CHECK(tap_label("设备", 0));
    run(9000);
    shot("20_device_cleaned");
    CHECK(tap_label("首页", 0));
    run(700);

    printf("息屏与唤醒\n");
    ui_backend_get_settings(&cfg);
    CHECK(!am_ui_asleep());
    run((uint32_t)cfg.screen_off_s * 1000u + 2000u);
    CHECK(am_ui_asleep());
    CHECK(sim_backend_backlight() == 0);
    CHECK(tap_label("ppm", 0)); /* 这一下只应唤醒，不应跳到趋势页 */
    run(800);
    CHECK(!am_ui_asleep());
    CHECK(sim_backend_backlight() == cfg.brightness);
    CHECK(am_ui_current_page() == AM_UI_PAGE_HOME);
    CHECK(tap_label("ppm", 0)); /* 唤醒后恢复正常响应 */
    run(800);
    CHECK(am_ui_current_page() == AM_UI_PAGE_TREND);

    printf("浅色主题（截图卷帘）\n");
    CHECK(!bg_is_light());
    CHECK(tap_label("设置", 0));
    run(700);
    lv_obj_t *tseg = find_seg(lv_screen_active(), "深色");
    CHECK(tseg != NULL);
    if (tseg) {
        tap_segment(tseg, 1, 3);
        run(200);
        CHECK(ui_fx_busy());
        shot("21_theme_wipe"); /* 新主题从上往下盖过旧主题，正到一半 */
        run(900);
        CHECK(!ui_fx_busy());
    }
    ui_backend_get_settings(&cfg);
    CHECK(cfg.theme == 1);
    CHECK(bg_is_light());
    CHECK(am_ui_current_page() == AM_UI_PAGE_SETTINGS); /* 重建后留在原页面 */
    check_layout("浅色");
    tseg = find_seg(lv_screen_active(), "深色");
    CHECK(tseg && lv_buttonmatrix_has_button_ctrl(tseg, 1, LV_BUTTONMATRIX_CTRL_CHECKED));
    shot("22_light_settings");
    CHECK(tap_label("首页", 0));
    run(1200);
    shot("23_light_home");
    CHECK(tap_label("趋势", 0));
    run(900);
    CHECK(find_label("ppm", 0) != NULL); /* 重建前趋势页看的是 CO₂，重建后仍是 */
    shot("24_light_trend");
    CHECK(tap_label("设备", 0));
    run(900);
    shot("25_light_device");
    CHECK(tap_label("固件", 0));
    run(1800);
    CHECK(sheet_open());
    CHECK(tap_label("打开", 0));
    run(1000);
    shot("26_light_ota");
    CHECK(tap_label(LV_SYMBOL_CLOSE, 0));
    run(800);
    CHECK(!sheet_open());
    ui_backend_get_status(&st);
    CHECK(!st.ota.lan_on); /* 关面板就关掉上传页 */
    CHECK(tap_label("设置", 0));
    run(700);
    CHECK(tap_label("Wi-Fi", 0));
    run(2400);
    CHECK(find_label("Guest", 0) != NULL);
    shot("26_light_wifi");
    CHECK(tap_label(LV_SYMBOL_CLOSE, 0));
    run(800);
    CHECK(!sheet_open());

    printf("重启\n");
    CHECK(tap_label("重启", 0));
    run(300);
    CHECK(find_label("再按一次重启", 0) != NULL && sim_backend_restarts() == 0);
    shot("29_reboot_confirm");
    run(3500); /* 超时没再按：恢复原样 */
    CHECK(find_label("重启", 0) != NULL && sim_backend_restarts() == 0);
    CHECK(tap_label("重启", 0));
    run(300);
    CHECK(tap_label("再按一次重启", 0));
    run(300);
    CHECK(find_label("正在重启", 0) != NULL && sim_backend_restarts() == 1);

    printf("自动主题（模拟时间 21:30 → 深色）\n");
    tseg = find_seg(lv_screen_active(), "深色");
    CHECK(tseg != NULL);
    if (tseg) {
        tap_segment(tseg, 2, 3);
        run(1000);
    }
    ui_backend_get_settings(&cfg);
    CHECK(cfg.theme == 2);
    CHECK(!bg_is_light());
    CHECK(am_ui_current_page() == AM_UI_PAGE_SETTINGS);
    CHECK(tap_label("首页", 0)); /* 重建后触摸照常 */
    run(700);
    CHECK(am_ui_current_page() == AM_UI_PAGE_HOME);

    printf("CO₂ 校准\n");
    CHECK(tap_label("设置", 0));
    run(700);
    CHECK(tap_label("校准", 0));
    run(800);
    CHECK(sheet_open());
    CHECK(find_label("校准为 430 ppm", 0) != NULL);
    shot("27_co2_calibrate");
    CHECK(tap_label("校准为 430 ppm", 0));
    run(1500);
    CHECK(g_fake.scd_frc_count == 1 && g_fake.scd_frc_target == 430);
    run(1000);
    CHECK(sheet_open()); /* 面板留着，按钮显示读数过渡的倒计时 */
    CHECK(top_sheet() && find_prefix_in(top_sheet(), "读数过渡中 ") != NULL);
    shot("28_co2_settling");
    ui_backend_get_status(&st);
    CHECK(st.app.co2_frc.state == AM_FRC_OK);
    run(8000);
    ui_backend_get_status(&st);
    CHECK((st.app.values.valid & AM_BIT(AM_M_CO2)) && st.app.values.v[AM_M_CO2] > 390.f &&
          st.app.values.v[AM_M_CO2] < 470.f);
    CHECK(tap_label(LV_SYMBOL_CLOSE, 0));
    run(800);
    CHECK(!sheet_open());

    printf("传感器故障\n");
    CHECK(tap_label("首页", 0));
    run(700);
    sim_backend_set_air(4); /* SPS30 供电接触不良 */
    run(5000);
    ui_backend_get_status(&st);
    CHECK(st.app.sensor[AM_SENSOR_SPS30].state == AM_SS_BAD_DATA && !(st.app.values.valid & AM_BIT(AM_M_PM25)));
    CHECK(find_label("SPS30 数据异常", 0) != NULL);
    shot("30_fault_sps30_home");
    CHECK(tap_label("设备", 0));
    run(900);
    CHECK(find_label("数据异常", 0) != NULL);
    shot("31_fault_sps30_device");
    g_fake.bus_shorted = true; /* 整条总线被拉住 */
    run(8000);
    ui_backend_get_status(&st);
    CHECK(st.app.bus_fault);
    CHECK(find_label("总线故障", 3) != NULL);
    CHECK(find_label("通信故障", 0) == NULL);
    shot("32_fault_bus_device");
    CHECK(tap_label("首页", 0));
    run(20000);
    CHECK(find_label("传感器总线故障", 0) != NULL);
    shot("33_fault_bus_home");
    g_fake.bus_shorted = false;
    sim_backend_set_air(0);
    run(50000);
    ui_backend_get_status(&st);
    CHECK(!st.app.bus_fault && st.app.sensor[AM_SENSOR_SPS30].state == AM_SS_OK);
    CHECK(find_label("传感器总线故障", 0) == NULL);

    printf("固件升级\n");
    const int restarts = sim_backend_restarts();
    CHECK(tap_label("设备", 0));
    run(900);
    CHECK(find_label("有新版本 0.2.1", 0) != NULL); /* 浅色主题那一段打开过面板，已经查到 */
    shot("34_device_new_version");
    CHECK(tap_label("固件", 0));
    run(1800);
    CHECK(sheet_open());
    CHECK(find_label("安装", 1) != NULL && find_label("安装", 2) == NULL); /* 在线、存储卡各一个 */
    shot("35_ota");
    CHECK(tap_label("安装", 0));
    run(700);
    CHECK(find_label("再按一次", 0) != NULL);
    ui_backend_get_status(&st);
    CHECK(st.ota.state == UI_OTA_IDLE);
    run(3500); /* 超时没再按：恢复原样 */
    CHECK(find_label("再按一次", 0) == NULL);
    ui_backend_get_status(&st);
    CHECK(st.ota.state == UI_OTA_IDLE);

    sim_backend_ota_fail_next("下载中断");
    CHECK(tap_label("安装", 0));
    run(200);
    CHECK(tap_label("再按一次", 0));
    run(1000);
    ui_backend_get_status(&st);
    CHECK(st.ota.state == UI_OTA_WRITING && st.ota.src == UI_OTA_ONLINE);
    CHECK(tap_label("安装", 1)); /* 升级途中按别的来源没有反应 */
    run(100);
    CHECK(find_label("再按一次", 0) == NULL);
    run(1000);
    CHECK(find_label("升级失败：下载中断", 0) != NULL);
    shot("36_ota_failed");
    run(3000);

    CHECK(tap_label("安装", 1));
    run(200);
    CHECK(tap_label("再按一次", 0));
    run(2000);
    ui_backend_get_status(&st);
    CHECK(st.ota.state == UI_OTA_WRITING && st.ota.src == UI_OTA_SD);
    shot("37_ota_writing");
    run(1800);
    CHECK(find_label("升级完成，正在重启", 0) != NULL);
    shot("38_ota_done");
    run(2500);
    CHECK(sim_backend_restarts() == restarts + 1);

    CHECK(tap_label("打开", 0));
    run(800);
    CHECK(find_label("http://192.168.1.23    验证码 402916", 0) != NULL);
    shot("39_ota_lan");
    CHECK(sim_backend_ota_lan_upload());
    CHECK(tap_label(LV_SYMBOL_CLOSE, 0)); /* 上传途中关掉面板：升级照样进行，用提示条告诉结果 */
    run(3800);
    CHECK(!sheet_open());
    CHECK(find_label("升级完成，正在重启", 0) != NULL);
    run(3000);
    CHECK(sim_backend_restarts() == restarts + 2);

    sim_backend_ota_set("0.2.0", "", "0.2.1");
    CHECK(tap_label("固件", 0));
    run(1800);
    CHECK(find_label("已是最新", 0) != NULL && find_label("未检测到", 0) != NULL); /* 模拟器这时没插卡 */
    CHECK(find_label("安装", 0) == NULL && find_label("检查", 1) == NULL);
    CHECK(find_label("0.2.0（0.2.1 没能正常启动，已退回）", 0) != NULL);
    shot("40_ota_rolled_back");
    CHECK(tap_label(LV_SYMBOL_CLOSE, 0));
    run(800);
    CHECK(find_label("0.2.0", 0) != NULL); /* 设备页那一行恢复成当前版本 */

    printf("\n");
    pipeline_report();
    CHECK(s_pipe.frames > 200);
    CHECK(s_pipe.mismatch == 0);
    CHECK(s_pipe.bad_write == 0);
    perf_report();
    printf("\n界面检查 %d 项，失败 %d 项\n", s_checks, s_fail);
    return s_fail;
}

/* ── 性能测试：跑一遍 am_ui_bench 的脚本，再加两次手指拖动；按标定系数估算 P4 上的帧时间 ── */
static bool s_bench_done;
static void bench_done(void)
{
    s_bench_done = true;
}

int sim_shot_bench(double k_frame, double k_snap, double ppa_mpx)
{
    run(1500);
    s_bench_done = false;
    am_ui_bench_start(bench_done);
    while (!s_bench_done) {
        run(16);
    }
    swipe(-1);
    run(900);
    swipe(+1);
    run(900);
    pipeline_report();

    const ui_perf_session_t *s;
    int n = ui_perf_sessions(&s);
    printf("\n%-10s %5s %9s %9s %8s %8s %8s", "过渡", "帧数", "旋转px/帧", "合成px/帧", "PC均ms", "PC最长",
           "PC截图");
    if (k_frame > 0) {
        printf(" | P4 估算：渲染 ×%.0f，截图 ×%.0f，PPA %.0f Mpx/s，56 Hz\n", k_frame, k_snap, ppa_mpx);
        printf("%-10s %5s %9s %9s %8s %8s %8s | %7s %7s %7s %7s %7s %7s %8s\n", "", "", "", "", "", "", "", "渲染ms",
               "旋转ms", "合成ms", "帧ms", "最坏ms", "帧率", "起步ms");
    } else {
        printf("\n");
    }
    for (int i = 0; i < n; i++) {
        if (s[i].frames == 0) {
            continue;
        }
        double px = (double)s[i].px_sum / s[i].frames;
        double cpx = (double)s[i].comp_sum / s[i].frames;
        double pc = s[i].render_sum / 1000.0 / s[i].frames;
        printf("%-10s %5u %9.0f %9.0f %8.3f %8.3f %8.2f", s[i].name, s[i].frames, px, cpx, pc,
               s[i].render_max / 1000.0, s[i].prep_us / 1000.0);
        if (k_frame <= 0) {
            printf("\n");
            continue;
        }
        double r = pc * k_frame;
        double rot = px / (ppa_mpx * 1000.0);  /* ms */
        double comp = cpx / (ppa_mpx * 1000.0); /* 合成按块拷贝，吞吐按旋转的同一个保守值算 */
        /* 渲染第 n+1 块与 PPA 旋转第 n 块并行：帧时间≈两者较大者 + 较小者的一块（9 块里的 1 块）+ 合成 + 换页提交 */
        double frame = (r > rot ? r : rot) + (r < rot ? r : rot) / 9.0 + comp + 0.5;
        double worst = r + rot + comp + 0.5; /* 完全不并行 */
        double fps = frame <= 1000.0 / 56.0 ? 56.0 : 1000.0 / frame;
        /* 起步：点下到画面开始动 = LVGL 截图 + PPA 拷屏/写纹理 + 第一帧 */
        double start = s[i].prep_us / 1000.0 * k_snap + (double)s[i].ppa_px / (ppa_mpx * 1000.0) + frame;
        printf(" | %7.1f %7.1f %7.1f %7.1f %7.1f %7.1f %8.0f\n", r, rot, comp, frame, worst, fps, start);
    }
    return (s_pipe.mismatch || s_pipe.bad_write) ? 1 : 0;
}

