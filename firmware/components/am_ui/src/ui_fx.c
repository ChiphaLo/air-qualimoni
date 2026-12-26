/* 过渡动画。两条实现：
 *
 * 合成（首选）：显示驱动支持合成层时（ui_backend.h 的 ui_comp_*），过渡期间屏幕上放一块什么都不画的"空洞"遮罩，
 *   挡住下面的真实控件；窗口里的画面由显示驱动每帧用 PPA 把几张纹理直接拷进帧缓冲。CPU 每帧几乎不干活，
 *   也不再逐帧旋转。纹理的来源：
 *     - 当前屏幕：直接从最新一帧的帧缓冲拷出来（不用重画），过渡一开始就能动；
 *     - 别的页面：页面缓存。空闲时（无人触摸 1.5 s 以上）每秒最多预渲染一页，30 s 以上的旧图重画；
 *       离开某页时，刚从屏幕拷下的那张就成为它的缓存。
 *     - 面板：滑入时截一次图；滑入前的整屏背景留着，滑出时直接用。
 * 图片（退路）：不支持合成层时（PC 窗口模拟器），用 LVGL 截图 + 移动图片对象。
 * 卷帘式主题切换每帧只重画一条边缘，仍由 LVGL 画。
 *
 * 其它约定：同一时间只做一个过渡，新的过渡开始前先把旧的直接做完；动画结束后删掉遮罩，
 * 露出的真实界面与最后一帧一致（缓存的页面图片可能比实际旧几十秒，数值在落定那一帧刷新）。 */
#include "ui_internal.h"

#include "src/core/lv_obj_event_private.h" /* lv_cover_check_info_t：要把"不覆盖"改成"覆盖"，公开接口只能往更弱改 */
#include "src/draw/lv_draw_private.h"       /* lv_layer_t 的裁剪区：卷帘时新旧两张图各画一部分 */
#include "src/misc/cache/instance/lv_image_cache.h"

#define WARM_PERIOD_MS 1000 /* 页面缓存的空闲预渲染：检查周期 */
#define WARM_IDLE_MS 1500   /* 无人触摸这么久才预渲染 */
#define WARM_AGE_MS 30000   /* 缓存比这更旧就重画 */
#define BG_SLOTS 2          /* 面板背景：最多两层面板叠着（Wi-Fi 列表 + 密码键盘） */

typedef enum { FX_NONE = 0, FX_SLIDE, FX_DRAG, FX_SHEET_IN, FX_SHEET_OUT, FX_WIPE } fx_kind_t;

static struct {
    fx_kind_t kind;
    lv_obj_t *ov;
    lv_obj_t *img[2];
    lv_draw_buf_t *buf[2];
    int dir;
    int32_t sheet_y;
    ui_fx_progress_t progress;
    /* 面板滑入：等调用方把内容填完再截图 */
    lv_obj_t *sheet;
    lv_timer_t *sheet_timer;
    /* 页面 */
    lv_obj_t *pager;
    ui_fx_prepare_t prepare;
    lv_draw_buf_t *page_buf[AM_UI_PAGE_COUNT];
    lv_obj_t *page_img[AM_UI_PAGE_COUNT];
    bool drag_failed;
    int drag_page;      /* 开始拖动时停在的页 */
    ui_tex_t *drag_tex; /* 它的画面（从屏幕拷的） */
    /* 合成 */
    bool comp;
    lv_area_t win;
    ui_comp_layer_t L[3];
    int nl;
    /* 主题 */
    lv_draw_buf_t *fade_old;
    int32_t wipe_y;
} fx;

/* 纹理缓存 */
static struct {
    bool probed, off; /* off = 显示驱动不支持合成层 */
    ui_tex_t *page[AM_UI_PAGE_COUNT];
    bool valid[AM_UI_PAGE_COUNT];
    bool soon[AM_UI_PAGE_COUNT]; /* 图是从屏幕拷的（可能带着按下状态）：空闲时尽快重画 */
    uint32_t stamp[AM_UI_PAGE_COUNT];
    ui_tex_t *grab;  /* 从屏幕拷当前页用的备用纹理 */
    ui_tex_t *sheet; /* 面板（整屏大小） */
    struct {
        lv_obj_t *owner; /* 哪个面板滑入前的背景；NULL = 空闲 */
        ui_tex_t *tex;
    } bg[BG_SLOTS];
    bool stale; /* 合成刚结束，最新一帧还是合成出来的画面 */
    lv_timer_t *warm;
    bool hooked;
} tc;

static lv_draw_buf_t *snap(lv_obj_t *obj)
{
    int64_t t0 = ui_backend_time_us();
    lv_obj_update_layout(obj);
    lv_draw_buf_t *b = lv_snapshot_take(obj, LV_COLOR_FORMAT_RGB565);
    ui_perf_add_prep(ui_backend_time_us() - t0);
    return b;
}

static void buf_free(lv_draw_buf_t **b)
{
    if (*b) {
        lv_image_cache_drop(*b);
        lv_draw_buf_destroy(*b);
        *b = NULL;
    }
}

static void free_all(void)
{
    for (int i = 0; i < 2; i++) {
        buf_free(&fx.buf[i]);
        fx.img[i] = NULL;
    }
    for (int i = 0; i < AM_UI_PAGE_COUNT; i++) {
        buf_free(&fx.page_buf[i]);
        fx.page_img[i] = NULL;
    }
}

/* ── 合成层与纹理缓存 ── */
static bool comp_on(void)
{
    if (!tc.probed) {
        tc.probed = true;
        tc.grab = ui_comp_tex_new(UI_PAGE_W, UI_PAGE_H);
        tc.off = tc.grab == NULL;
    }
    return !tc.off;
}

static bool sheet_open(void)
{
    lv_obj_t *scr = lv_screen_active();
    for (uint32_t i = 0; i < lv_obj_get_child_count(scr); i++) {
        lv_obj_t *o = lv_obj_get_child(scr, (int32_t)i);
        if (lv_obj_has_flag(o, UI_FLAG_SHEET) && !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
            return true;
        }
    }
    return false;
}

static void refr_ready_cb(lv_event_t *e)
{
    (void)e;
    if (!fx.comp) {
        tc.stale = false;
    }
}

/* 从屏幕拷图之前：合成刚结束、真实界面还没画出来过，就先画一帧 */
static void screen_settle(void)
{
    if (tc.stale) {
        lv_refr_now(NULL);
        tc.stale = false;
    }
}

static ui_tex_t *page_slot(int i)
{
    if (!tc.page[i]) {
        tc.page[i] = ui_comp_tex_new(UI_PAGE_W, UI_PAGE_H);
    }
    return tc.page[i];
}

/* 用 LVGL 把第 i 页渲染一遍写进缓存（P4 上几十毫秒） */
static bool page_render(int i)
{
    ui_tex_t *t = page_slot(i);
    if (!t || !fx.pager) {
        return false;
    }
    if (fx.prepare) {
        fx.prepare(i);
    }
    lv_draw_buf_t *b = snap(lv_obj_get_child(fx.pager, i));
    bool ok = b && ui_comp_tex_load(t, b);
    buf_free(&b);
    ui_perf_add_ppa(UI_PAGE_W * UI_PAGE_H);
    tc.valid[i] = ok;
    tc.soon[i] = false;
    tc.stamp[i] = lv_tick_get();
    return ok;
}

static ui_tex_t *page_ready(int i)
{
    if (!tc.valid[i] && !page_render(i)) {
        return NULL;
    }
    return tc.page[i];
}

/* 当前停在第 page 页：直接从帧缓冲把内容区拷出来。成功后这张图就是该页最新的缓存 */
static ui_tex_t *page_grab(int page)
{
    if (!fx.pager || lv_obj_get_scroll_y(fx.pager) != page * UI_PAGE_H || sheet_open()) {
        return NULL;
    }
    screen_settle();
    if (!tc.grab) {
        tc.grab = ui_comp_tex_new(UI_PAGE_W, UI_PAGE_H);
    }
    if (!tc.grab || !ui_comp_tex_grab(tc.grab, UI_RAIL_W, 0)) {
        return NULL;
    }
    ui_perf_add_ppa(UI_PAGE_W * UI_PAGE_H);
    ui_tex_t *t = tc.grab;
    if (!ui_toast_shown()) { /* 画面上有提示条时不留作缓存 */
        tc.grab = tc.page[page];
        tc.page[page] = t;
        tc.valid[page] = true;
        tc.soon[page] = true;
        tc.stamp[page] = lv_tick_get();
    }
    return t;
}

static void warm_cb(lv_timer_t *t)
{
    (void)t;
    if (tc.off || !tc.probed || !fx.pager || fx.kind != FX_NONE || am_ui_asleep() ||
        lv_display_get_inactive_time(NULL) < WARM_IDLE_MS) {
        return;
    }
    const uint32_t now = lv_tick_get();
    const int cur = (int)am_ui_current_page();
    int pick = -1;
    uint32_t worst = 0;
    for (int i = 0; i < AM_UI_PAGE_COUNT; i++) {
        if (i == cur) {
            continue;
        }
        uint32_t age = !tc.valid[i] ? UINT32_MAX : tc.soon[i] ? WARM_AGE_MS + 1 : lv_tick_diff(now, tc.stamp[i]);
        if (age > WARM_AGE_MS && age >= worst) {
            pick = i;
            worst = age;
        }
    }
    if (pick >= 0) {
        page_render(pick);
    }
}

void ui_fx_init(lv_obj_t *pager, ui_fx_prepare_t prepare)
{
    fx.pager = pager;
    fx.prepare = prepare;
    for (int i = 0; i < AM_UI_PAGE_COUNT; i++) {
        tc.valid[i] = false;
    }
    if (!tc.hooked) {
        tc.hooked = true;
        lv_display_add_event_cb(lv_display_get_default(), refr_ready_cb, LV_EVENT_REFR_READY, NULL);
        tc.warm = lv_timer_create(warm_cb, WARM_PERIOD_MS, NULL);
    }
}

void ui_fx_page_changed(int page)
{
    if (page >= 0 && page < AM_UI_PAGE_COUNT) {
        tc.valid[page] = false;
    }
}

int32_t ui_fx_comp_px(void)
{
    return fx.comp ? (int32_t)lv_area_get_size(&fx.win) : 0;
}

bool ui_fx_comp_win(lv_area_t *out)
{
    if (fx.comp) {
        *out = fx.win;
    }
    return fx.comp;
}

static void comp_apply(void)
{
    ui_comp_set(&fx.win, fx.L, fx.nl, UI_C_BG);
    lv_obj_invalidate(fx.ov);
}

static void comp_stop(void)
{
    if (fx.comp) {
        ui_comp_set(NULL, NULL, 0, UI_C_BG);
        fx.comp = false;
        fx.nl = 0;
        tc.stale = true;
        /* 合成期间窗口里的作废都被显示驱动忽略了：整块重画一次真实界面 */
        lv_obj_invalidate_area(lv_screen_active(), &fx.win);
    }
}

/* ── 遮罩 ── */
/* 遮罩被删（正常结束，或者重建界面时被一起清掉）：停动画、关合成、放内存、复位状态 */
static void ov_deleted_cb(lv_event_t *e)
{
    (void)e;
    lv_anim_delete(&fx, NULL);
    comp_stop();
    free_all();
    fx.ov = NULL;
    fx.kind = FX_NONE;
    fx.progress = NULL;
    fx.drag_tex = NULL;
    ui_perf_end();
}

/* 遮罩不画底色（图片铺满，或者合成时干脆什么都不画），但要告诉 LVGL 它挡住了下面 */
static void cover_cb(lv_event_t *e)
{
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    lv_cover_check_info_t *info = lv_event_get_param(e);
    const lv_area_t *c = info->area;
    if (info->res != LV_COVER_RES_MASKED && c->x1 >= a.x1 && c->y1 >= a.y1 && c->x2 <= a.x2 && c->y2 <= a.y2) {
        info->res = LV_COVER_RES_COVER;
    }
}

/* filled = 图片在任何时刻都铺满遮罩（或者是合成用的空洞） */
static lv_obj_t *overlay(int32_t x, int32_t y, int32_t w, int32_t h, bool filled)
{
    lv_obj_t *o = ui_box(lv_screen_active());
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if (filled) {
        lv_obj_add_event_cb(o, cover_cb, LV_EVENT_COVER_CHECK, NULL);
    } else {
        lv_obj_set_style_bg_color(o, UI_C_BG, 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE); /* 动画期间的点按落在遮罩上，不会点到下面 */
    lv_obj_add_event_cb(o, ov_deleted_cb, LV_EVENT_DELETE, NULL);
    return o;
}

/* 合成用的空洞：盖住 win，自己不画 */
static void hole(int32_t x, int32_t y, int32_t w, int32_t h)
{
    fx.win = (lv_area_t){x, y, x + w - 1, y + h - 1};
    fx.ov = overlay(x, y, w, h, true);
    fx.comp = true;
}

static lv_obj_t *image(lv_obj_t *parent, lv_draw_buf_t *b, int32_t x, int32_t y)
{
    lv_obj_t *i = lv_image_create(parent);
    lv_image_set_src(i, b);
    lv_obj_remove_flag(i, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(i, x, y);
    return i;
}

static void end(void)
{
    ui_fx_progress_t p = fx.progress;
    fx.progress = NULL;
    comp_stop(); /* 先关合成再删遮罩：删遮罩时的作废要算数 */
    if (fx.ov) {
        lv_obj_delete(fx.ov); /* → ov_deleted_cb */
    } else {
        fx.kind = FX_NONE;
        ui_perf_end();
    }
    if (p) {
        p(1000);
    }
}

static void anim_done(lv_anim_t *a)
{
    (void)a;
    end();
}

static void start_anim(lv_anim_exec_xcb_t exec, int32_t from, int32_t to, uint32_t ms, lv_anim_path_cb_t path)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &fx);
    lv_anim_set_exec_cb(&a, exec);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, path);
    lv_anim_set_completed_cb(&a, anim_done);
    lv_anim_start(&a);
}

bool ui_fx_busy(void)
{
    return fx.kind != FX_NONE;
}

void ui_fx_finish(void)
{
    switch (fx.kind) {
    case FX_SHEET_IN:
        if (fx.sheet_timer) { /* 还没开始：直接显示面板 */
            lv_timer_delete(fx.sheet_timer);
            fx.sheet_timer = NULL;
            if (fx.sheet) {
                lv_obj_remove_flag(fx.sheet, LV_OBJ_FLAG_HIDDEN);
            }
            fx.sheet = NULL;
        }
        end();
        break;
    case FX_SLIDE:
    case FX_SHEET_OUT:
    case FX_WIPE:
        lv_anim_delete(&fx, NULL);
        end();
        break;
    default: /* 拖动由 ui_main 负责结束 */
        break;
    }
}

/* ── 换页 ── */
static void slide_exec(void *var, int32_t v)
{
    (void)var;
    int32_t off = UI_PAGE_H * v / 1000;
    if (fx.comp) {
        fx.L[0].y = -fx.dir * off;
        fx.L[1].y = fx.dir * (UI_PAGE_H - off);
        comp_apply();
    } else {
        lv_obj_set_y(fx.img[0], -fx.dir * off);
        lv_obj_set_y(fx.img[1], fx.dir * (UI_PAGE_H - off));
    }
    if (fx.progress) {
        fx.progress(v);
    }
}

static bool slide_comp(int from, int to)
{
    ui_tex_t *a = page_grab(from);
    if (!a) {
        a = page_ready(from);
    }
    ui_tex_t *b = a ? page_ready(to) : NULL;
    if (!a || !b) {
        return false;
    }
    hole(UI_RAIL_W, 0, UI_PAGE_W, UI_PAGE_H);
    fx.L[0] = (ui_comp_layer_t){a, UI_RAIL_W, 0};
    fx.L[1] = (ui_comp_layer_t){b, UI_RAIL_W, fx.dir * UI_PAGE_H};
    fx.nl = 2;
    comp_apply();
    return true;
}

bool ui_fx_slide(int from, int to, ui_fx_progress_t progress)
{
    ui_fx_finish();
    if (!fx.pager || from == to) {
        return false;
    }
    ui_perf_begin("换页");
    fx.dir = to > from ? 1 : -1;
    if (comp_on() && slide_comp(from, to)) {
        fx.kind = FX_SLIDE;
        fx.progress = progress;
        start_anim(slide_exec, 0, 1000, UI_ANIM_PAGE, lv_anim_path_ease_out);
        return true;
    }
    if (fx.prepare) {
        fx.prepare(to);
    }
    fx.buf[0] = snap(lv_obj_get_child(fx.pager, from));
    fx.buf[1] = snap(lv_obj_get_child(fx.pager, to));
    if (!fx.buf[0] || !fx.buf[1]) {
        free_all();
        ui_perf_end();
        return false;
    }
    fx.kind = FX_SLIDE;
    fx.progress = progress;
    fx.ov = overlay(UI_RAIL_W, 0, UI_PAGE_W, UI_PAGE_H, true); /* 两页首尾相接，正好铺满 */
    fx.img[0] = image(fx.ov, fx.buf[0], 0, 0);
    fx.img[1] = image(fx.ov, fx.buf[1], 0, fx.dir * UI_PAGE_H);
    start_anim(slide_exec, 0, 1000, UI_ANIM_PAGE, lv_anim_path_ease_out);
    return true;
}

/* ── 拖动翻页 ── */
static void drag_fail(void)
{
    /* 内存不够：撤掉遮罩，直接画真实页面 */
    comp_stop();
    if (fx.ov) {
        lv_obj_delete(fx.ov);
    }
    fx.kind = FX_DRAG;
    fx.drag_failed = true;
}

void ui_fx_drag_begin(lv_obj_t *pager, ui_fx_prepare_t prepare)
{
    if (fx.kind == FX_DRAG) {
        return;
    }
    ui_fx_finish();
    ui_perf_begin("拖动翻页");
    fx.kind = FX_DRAG;
    fx.pager = pager;
    fx.prepare = prepare;
    fx.drag_failed = false;
    fx.drag_tex = NULL;
    fx.drag_page = (int)((lv_obj_get_scroll_y(pager) + UI_PAGE_H / 2) / UI_PAGE_H);
    if (comp_on()) {
        fx.drag_tex = page_grab(fx.drag_page);
        hole(UI_RAIL_W, 0, UI_PAGE_W, UI_PAGE_H); /* 拖过头时首尾页外面填底色 */
    } else {
        fx.ov = overlay(UI_RAIL_W, 0, UI_PAGE_W, UI_PAGE_H, false); /* 拖过头时首尾页外面露出底色 */
    }
    lv_obj_remove_flag(fx.ov, LV_OBJ_FLAG_CLICKABLE); /* 手指还按在页面上，别抢 */
    ui_fx_drag_update();
}

void ui_fx_drag_update(void)
{
    if (fx.kind != FX_DRAG || fx.drag_failed) {
        return;
    }
    int32_t y = lv_obj_get_scroll_y(fx.pager);
    if (fx.comp) {
        int n = 0;
        for (int i = 0; i < AM_UI_PAGE_COUNT && n < 3; i++) {
            int32_t top = i * UI_PAGE_H - y;
            if (top >= UI_PAGE_H || top + UI_PAGE_H <= 0) {
                continue;
            }
            ui_tex_t *t = (i == fx.drag_page && fx.drag_tex) ? fx.drag_tex : page_ready(i);
            if (!t) {
                drag_fail();
                return;
            }
            fx.L[n++] = (ui_comp_layer_t){t, UI_RAIL_W, top};
        }
        fx.nl = n;
        comp_apply();
        return;
    }
    for (int i = 0; i < AM_UI_PAGE_COUNT; i++) {
        int32_t top = i * UI_PAGE_H - y;
        bool visible = top < UI_PAGE_H && top + UI_PAGE_H > 0;
        if (visible && !fx.page_img[i]) {
            if (fx.prepare) {
                fx.prepare(i);
            }
            fx.page_buf[i] = snap(lv_obj_get_child(fx.pager, i));
            if (!fx.page_buf[i]) {
                drag_fail();
                return;
            }
            fx.page_img[i] = image(fx.ov, fx.page_buf[i], 0, top);
        }
        if (fx.page_img[i]) {
            lv_obj_set_y(fx.page_img[i], top);
            if (visible) {
                lv_obj_remove_flag(fx.page_img[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(fx.page_img[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}

bool ui_fx_drag_active(void)
{
    return fx.kind == FX_DRAG;
}

void ui_fx_drag_end(void)
{
    if (fx.kind != FX_DRAG) {
        return;
    }
    fx.drag_failed = false;
    end();
}

/* ── 面板 ── */
/* 某个面板滑入前的背景放在哪一格。面板删掉时腾出这一格 */
static void bg_owner_deleted_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target_obj(e);
    for (int i = 0; i < BG_SLOTS; i++) {
        if (tc.bg[i].owner == o) {
            tc.bg[i].owner = NULL;
        }
    }
}

static ui_tex_t *bg_find(lv_obj_t *sheet)
{
    for (int i = 0; i < BG_SLOTS; i++) {
        if (tc.bg[i].owner == sheet && tc.bg[i].tex) {
            return tc.bg[i].tex;
        }
    }
    return NULL;
}

static ui_tex_t *bg_take(lv_obj_t *sheet)
{
    int k = -1;
    for (int i = 0; i < BG_SLOTS && k < 0; i++) {
        if (tc.bg[i].owner == sheet || tc.bg[i].owner == NULL) {
            k = i;
        }
    }
    if (k < 0) {
        k = 0; /* 都占着（不应发生）：挤掉最早的 */
    }
    if (!tc.bg[k].tex) {
        tc.bg[k].tex = ui_comp_tex_new(UI_W, UI_H);
    }
    if (tc.bg[k].owner != sheet) {
        tc.bg[k].owner = sheet;
        lv_obj_add_event_cb(sheet, bg_owner_deleted_cb, LV_EVENT_DELETE, NULL);
    }
    return tc.bg[k].tex;
}

static ui_tex_t *sheet_tex(void)
{
    if (!tc.sheet) {
        tc.sheet = ui_comp_tex_new(UI_W, UI_H);
    }
    return tc.sheet;
}

/* 面板图片在上、背景图片在下；背景图片只留面板上方露出的那一截，不画被面板挡住的部分 */
static void sheet_exec(void *var, int32_t v)
{
    (void)var;
    if (fx.comp) {
        fx.L[0].y = v;
        comp_apply();
        return;
    }
    lv_obj_set_y(fx.img[1], v);
    lv_obj_set_height(fx.img[0], v);
}

static void sheet_deleted_cb(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == fx.sheet) {
        fx.sheet = NULL;
    }
}

/* 合成只处理整屏大小、停在 (0, 0) 的面板（现有面板都是这样），其它走图片 */
static bool sheet_fits(lv_obj_t *sheet)
{
    lv_obj_update_layout(sheet);
    return lv_obj_get_width(sheet) == UI_W && lv_obj_get_height(sheet) == UI_H && lv_obj_get_x(sheet) == 0 &&
           lv_obj_get_y(sheet) == 0;
}

/* 面板刚建好（隐藏着）：先把当前画面拷下来当背景并立即接管屏幕。
 * 否则在等调用方填内容的这一轮里，LVGL 会因为新建的整屏面板把整个屏幕重画一遍（P4 上一百多毫秒） */
static bool sheet_in_hold(lv_obj_t *sheet)
{
    if (!sheet_fits(sheet)) {
        return false;
    }
    screen_settle();
    ui_tex_t *bg = bg_take(sheet);
    if (!bg || !ui_comp_tex_grab(bg, 0, 0)) {
        return false;
    }
    ui_perf_add_ppa(UI_W * UI_H);
    hole(0, 0, UI_W, UI_H);
    fx.L[0] = (ui_comp_layer_t){bg, 0, 0};
    fx.nl = 1;
    comp_apply();
    return true;
}

static bool sheet_in_comp(lv_obj_t *sheet)
{
    ui_tex_t *bg = bg_find(sheet), *st = sheet_tex();
    if (!bg || !st) {
        return false;
    }
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_HIDDEN);
    lv_draw_buf_t *b = snap(sheet);
    bool ok = b && ui_comp_tex_load(st, b);
    buf_free(&b);
    ui_perf_add_ppa(UI_W * UI_H);
    if (!ok) {
        lv_obj_add_flag(sheet, LV_OBJ_FLAG_HIDDEN);
        return false;
    }
    fx.sheet_y = 0;
    fx.L[0] = (ui_comp_layer_t){st, 0, UI_H};
    fx.L[1] = (ui_comp_layer_t){bg, 0, 0};
    fx.nl = 2;
    comp_apply();
    start_anim(sheet_exec, UI_H, 0, UI_ANIM_MED, lv_anim_path_ease_out);
    return true;
}

static void sheet_in_start(lv_timer_t *t)
{
    (void)t;
    fx.sheet_timer = NULL;
    lv_obj_t *sheet = fx.sheet;
    fx.sheet = NULL;
    if (!sheet) { /* 还没开始就被删了 */
        end();
        return;
    }
    if (fx.comp && sheet_in_comp(sheet)) {
        return;
    }
    if (fx.ov) { /* 合成没接上：撤掉，走图片 */
        comp_stop();
        lv_obj_t *ov = fx.ov;
        lv_obj_remove_event_cb(ov, ov_deleted_cb);
        fx.ov = NULL;
        lv_obj_delete(ov);
    }
    fx.buf[0] = snap(lv_screen_active()); /* 面板还隐藏着：这是背景 */
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_HIDDEN);
    fx.buf[1] = snap(sheet);
    if (!fx.buf[0] || !fx.buf[1]) {
        free_all();
        end();
        return;
    }
    fx.sheet_y = lv_obj_get_y(sheet);
    fx.ov = overlay(0, 0, UI_W, UI_H, true);
    fx.img[0] = image(fx.ov, fx.buf[0], 0, 0);
    fx.img[1] = image(fx.ov, fx.buf[1], lv_obj_get_x(sheet), UI_H);
    lv_obj_set_height(fx.img[0], UI_H);
    start_anim(sheet_exec, UI_H, fx.sheet_y, UI_ANIM_MED, lv_anim_path_ease_out);
}

void ui_fx_sheet_in(lv_obj_t *sheet)
{
    ui_fx_finish();
    ui_perf_begin("面板滑入");
    fx.kind = FX_SHEET_IN;
    fx.sheet = sheet;
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(sheet, sheet_deleted_cb, LV_EVENT_DELETE, NULL);
    if (comp_on()) {
        sheet_in_hold(sheet);
    }
    fx.sheet_timer = lv_timer_create(sheet_in_start, 0, NULL);
    lv_timer_set_repeat_count(fx.sheet_timer, 1);
}

static bool sheet_out_comp(lv_obj_t *sheet)
{
    ui_tex_t *st = sheet_tex();
    if (!st || !sheet_fits(sheet)) {
        return false;
    }
    screen_settle();
    if (!ui_comp_tex_grab(st, 0, 0)) { /* 面板正铺满屏幕：最新一帧就是面板 */
        return false;
    }
    ui_perf_add_ppa(UI_W * UI_H);
    ui_tex_t *bg = bg_find(sheet);
    if (!bg) { /* 滑入时没留背景：现画一张 */
        lv_obj_add_flag(sheet, LV_OBJ_FLAG_HIDDEN);
        bg = bg_take(sheet);
        lv_draw_buf_t *b = bg ? snap(lv_screen_active()) : NULL;
        bool ok = b && ui_comp_tex_load(bg, b);
        buf_free(&b);
        ui_perf_add_ppa(UI_W * UI_H);
        if (!ok) {
            lv_obj_remove_flag(sheet, LV_OBJ_FLAG_HIDDEN);
            return false;
        }
    }
    hole(0, 0, UI_W, UI_H);
    fx.L[0] = (ui_comp_layer_t){st, 0, 0};
    fx.L[1] = (ui_comp_layer_t){bg, 0, 0};
    fx.nl = 2;
    comp_apply();
    /* 先接管屏幕再隐藏：隐藏引起的整屏重画落在合成窗口里，会被裁掉，第一帧不用让 LVGL 画整屏 */
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_HIDDEN);
    start_anim(sheet_exec, 0, UI_H, UI_ANIM_MED, lv_anim_path_ease_in);
    return true;
}

void ui_fx_sheet_out(lv_obj_t *sheet)
{
    ui_fx_finish();
    ui_perf_begin("面板滑出");
    if (comp_on() && sheet_out_comp(sheet)) {
        fx.kind = FX_SHEET_OUT;
        lv_obj_delete_async(sheet); /* 可能正处在面板里某个控件的事件回调中，不能当场删 */
        return;
    }
    fx.buf[1] = snap(sheet);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_HIDDEN);
    fx.buf[0] = fx.buf[1] ? snap(lv_screen_active()) : NULL;
    int32_t x = lv_obj_get_x(sheet), y = lv_obj_get_y(sheet);
    lv_obj_delete_async(sheet);
    if (!fx.buf[0] || !fx.buf[1]) {
        free_all();
        ui_perf_end();
        return;
    }
    fx.kind = FX_SHEET_OUT;
    fx.ov = overlay(0, 0, UI_W, UI_H, true);
    fx.img[0] = image(fx.ov, fx.buf[0], 0, 0);
    fx.img[1] = image(fx.ov, fx.buf[1], x, y);
    lv_obj_set_height(fx.img[0], y);
    start_anim(sheet_exec, y, UI_H, UI_ANIM_MED, lv_anim_path_ease_in);
}

/* ── 主题切换：新主题从上往下"卷帘"盖过旧主题 ──
 * 交叉淡化要把两张整屏图片逐像素混合，P4 上一帧要几十毫秒；卷帘每帧只有边缘附近一条在变（新图露出的
 * 几十行 + 边缘下方一道渐变阴影），开销与整屏无关。遮罩自己画：新图画在边缘以上，旧图画在边缘以下。 */
#define WIPE_SHADE 36

static bool area_and(lv_area_t *out, const lv_area_t *a, const lv_area_t *b)
{
    out->x1 = LV_MAX(a->x1, b->x1);
    out->y1 = LV_MAX(a->y1, b->y1);
    out->x2 = LV_MIN(a->x2, b->x2);
    out->y2 = LV_MIN(a->y2, b->y2);
    return out->x1 <= out->x2 && out->y1 <= out->y2;
}

static void wipe_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    const int32_t edge = a.y1 + fx.wipe_y;
    const lv_area_t clip = layer->_clip_area;
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    const lv_area_t part[2] = {{a.x1, edge, a.x2, a.y2}, {a.x1, a.y1, a.x2, edge - 1}}; /* 旧图在下、新图在上 */
    for (int i = 0; i < 2; i++) {
        if (area_and(&layer->_clip_area, &clip, &part[i])) {
            d.src = fx.buf[i];
            lv_draw_image(layer, &d, &a);
        }
    }
    layer->_clip_area = clip;
    if (fx.wipe_y < UI_H) {
        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.bg_grad.dir = LV_GRAD_DIR_VER;
        r.bg_grad.stops_count = 2;
        r.bg_grad.stops[0].color = lv_color_black();
        r.bg_grad.stops[0].opa = g_ui_pal.dark ? 120 : 70;
        r.bg_grad.stops[0].frac = 0;
        r.bg_grad.stops[1].color = lv_color_black();
        r.bg_grad.stops[1].opa = LV_OPA_TRANSP;
        r.bg_grad.stops[1].frac = 255;
        const lv_area_t band = {a.x1, edge, a.x2, edge + WIPE_SHADE - 1};
        lv_draw_rect(layer, &r, &band);
    }
}

static void wipe_exec(void *var, int32_t v)
{
    (void)var;
    lv_area_t a;
    lv_obj_get_coords(fx.ov, &a);
    /* 只作废上一帧边缘到这一帧边缘（含阴影）之间的那条 */
    lv_area_t strip = {a.x1, a.y1 + LV_MIN(fx.wipe_y, v), a.x2, a.y1 + LV_MAX(fx.wipe_y, v) + WIPE_SHADE};
    fx.wipe_y = v;
    lv_obj_invalidate_area(fx.ov, &strip);
}

void ui_fx_theme_prepare(void)
{
    ui_fx_finish();
    buf_free(&fx.fade_old);
    ui_perf_begin("主题切换");
    fx.fade_old = snap(lv_screen_active());
}

void ui_fx_theme_run(void)
{
    lv_draw_buf_t *old = fx.fade_old;
    fx.fade_old = NULL;
    lv_draw_buf_t *neu = old ? snap(lv_screen_active()) : NULL;
    if (!old || !neu) {
        buf_free(&old);
        buf_free(&neu);
        ui_perf_end();
        return;
    }
    fx.kind = FX_WIPE;
    fx.buf[0] = old;
    fx.buf[1] = neu;
    fx.wipe_y = 0;
    fx.ov = overlay(0, 0, UI_W, UI_H, true);
    lv_obj_add_event_cb(fx.ov, wipe_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    start_anim(wipe_exec, 0, UI_H, UI_ANIM_FADE, lv_anim_path_ease_in_out);
}

