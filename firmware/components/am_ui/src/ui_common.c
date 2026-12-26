#include "ui_internal.h"

lv_color_t ui_level_color(am_level_t lvl)
{
    switch (lvl) {
    case AM_LVL_GOOD:
        return UI_C_GOOD;
    case AM_LVL_FAIR:
        return UI_C_FAIR;
    case AM_LVL_POOR:
        return UI_C_POOR;
    case AM_LVL_BAD:
        return UI_C_BAD;
    default:
        return UI_C_DIM;
    }
}

const char *ui_level_text(am_level_t lvl)
{
    switch (lvl) {
    case AM_LVL_GOOD:
        return "优";
    case AM_LVL_FAIR:
        return "良";
    case AM_LVL_POOR:
        return "较差";
    case AM_LVL_BAD:
        return "很差";
    default:
        return "--";
    }
}

const char *ui_metric_name(am_metric_t m)
{
    static const char *const names[AM_M_COUNT] = {
        [AM_M_PM1] = "PM1.0", [AM_M_PM25] = "PM2.5", [AM_M_PM4] = "PM4.0", [AM_M_PM10] = "PM10", [AM_M_CO2] = "CO₂",
        [AM_M_TEMP] = "温度", [AM_M_RH] = "湿度",    [AM_M_VOC] = "VOC",   [AM_M_NOX] = "NOx",
    };
    return (m >= 0 && m < AM_M_COUNT) ? names[m] : "";
}

void ui_fmt_value(char *buf, size_t cap, float v, int decimals)
{
    if (v != v || v > 9999999.f || v < -9999999.f) {
        snprintf(buf, cap, "--");
        return;
    }
    static const char *const fmt[4] = {"%s%u", "%s%u.%01u", "%s%u.%02u", "%s%u.%03u"};
    decimals = decimals < 0 ? 0 : (decimals > 3 ? 3 : decimals);
    unsigned scale = 1;
    for (int i = 0; i < decimals; i++) {
        scale *= 10;
    }
    float sv = v * (float)scale;
    long iv = (long)(sv >= 0.f ? sv + 0.5f : sv - 0.5f);
    unsigned a = (unsigned)(iv < 0 ? -iv : iv);
    const char *sign = iv < 0 ? "-" : "";
    snprintf(buf, cap, fmt[decimals], sign, a / scale, a % scale);
}

void ui_fmt_clock(char *buf, size_t cap, uint32_t epoch, int tz_min)
{
    int h, mi;
    am_civil_from_ts((uint32_t)((int64_t)epoch + (int64_t)tz_min * 60), NULL, NULL, NULL, &h, &mi, NULL);
    snprintf(buf, cap, "%02d:%02d", h, mi);
}

ui_palette_t g_ui_pal;

void ui_palette_set(bool dark)
{
    if (dark) {
        g_ui_pal = (ui_palette_t){
            .bg = lv_color_hex(0x0D1117),
            .card = lv_color_hex(0x161C26),
            .card_pr = lv_color_hex(0x212A38),
            .line = lv_color_hex(0x263041),
            .text = lv_color_hex(0xEEF2F7),
            .muted = lv_color_hex(0x8793A8),
            .dim = lv_color_hex(0x4A5568),
            .accent = lv_color_hex(0x4CC2FF),
            .on_fill = lv_color_hex(0x0D1117),
            .good = lv_color_hex(0x34D399),
            .fair = lv_color_hex(0xFBBF24),
            .poor = lv_color_hex(0xFB923C),
            .bad = lv_color_hex(0xF87171),
            .dark = true,
        };
    } else {
        /* 白底上等级色要更深一档，才能和深色主题看起来一样醒目 */
        g_ui_pal = (ui_palette_t){
            .bg = lv_color_hex(0xEEF1F5),
            .card = lv_color_hex(0xFFFFFF),
            .card_pr = lv_color_hex(0xE3E8EF),
            .line = lv_color_hex(0xD5DCE5),
            .text = lv_color_hex(0x111827),
            .muted = lv_color_hex(0x5E6A7D),
            .dim = lv_color_hex(0xA3ADBC),
            .accent = lv_color_hex(0x0A84E0),
            .on_fill = lv_color_hex(0xFFFFFF),
            .good = lv_color_hex(0x059669),
            .fair = lv_color_hex(0xD98A04),
            .poor = lv_color_hex(0xEA580C),
            .bad = lv_color_hex(0xDC2626),
            .dark = false,
        };
    }
}

lv_obj_t *ui_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    /* 纯布局容器不接收触摸，否则会把点击和滑动从父对象手里截走；需要响应的再单独打开 */
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

lv_obj_t *ui_card(lv_obj_t *parent)
{
    lv_obj_t *o = ui_box(parent);
    lv_obj_set_style_bg_color(o, UI_C_CARD, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, UI_RADIUS, 0);
    lv_obj_set_style_pad_all(o, UI_PAD, 0);
    return o;
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text);
    return l;
}

void ui_set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

void ui_make_pressable(lv_obj_t *obj)
{
    static const lv_style_prop_t props[] = {LV_STYLE_BG_COLOR, LV_STYLE_TRANSFORM_WIDTH, LV_STYLE_TRANSFORM_HEIGHT, 0};
    static lv_style_transition_dsc_t tr;
    static lv_style_t st_base, st_pr;
    static bool inited;
    if (!inited) {
        inited = true;
        lv_style_transition_dsc_init(&tr, props, lv_anim_path_ease_out, UI_ANIM_FAST, 0, NULL);
        lv_style_init(&st_base);
        lv_style_set_transition(&st_base, &tr);
        lv_style_init(&st_pr);
        lv_style_set_transform_width(&st_pr, -6);
        lv_style_set_transform_height(&st_pr, -6);
        lv_style_set_transition(&st_pr, &tr);
    }
    lv_style_set_bg_color(&st_pr, UI_C_CARD_PR); /* 主题可能变过 */
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_style(obj, &st_base, 0);
    lv_obj_add_style(obj, &st_pr, LV_STATE_PRESSED);
}

lv_obj_t *ui_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *b = ui_box(parent);
    lv_obj_set_style_bg_color(b, UI_C_CARD_PR, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(b, 32, 0);
    lv_obj_set_style_pad_ver(b, 16, 0);
    ui_make_pressable(b);
    lv_obj_set_style_bg_color(b, UI_C_LINE, LV_STATE_PRESSED);
    lv_obj_t *l = ui_label(b, &am_font_28, UI_C_ACCENT, text);
    lv_obj_center(l);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user_data);
    }
    return b;
}

lv_obj_t *ui_segmented(lv_obj_t *parent, const char *const map[], uint32_t checked)
{
    lv_obj_t *seg = lv_buttonmatrix_create(parent);
    lv_buttonmatrix_set_map(seg, map);
    lv_buttonmatrix_set_button_ctrl_all(seg, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    lv_buttonmatrix_set_one_checked(seg, true);
    lv_buttonmatrix_set_button_ctrl(seg, checked, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_obj_set_style_bg_color(seg, UI_C_CARD, 0);
    lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(seg, 0, 0);
    lv_obj_set_style_radius(seg, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(seg, 8, 0);
    lv_obj_set_style_pad_gap(seg, 8, 0);
    lv_obj_set_style_bg_opa(seg, LV_OPA_TRANSP, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(seg, 0, LV_PART_ITEMS);
    lv_obj_set_style_radius(seg, LV_RADIUS_CIRCLE, LV_PART_ITEMS);
    lv_obj_set_style_text_color(seg, UI_C_MUTED, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(seg, UI_C_CARD_PR, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(seg, UI_C_TEXT, LV_PART_ITEMS | LV_STATE_CHECKED);
    return seg;
}

void ui_page_columns(lv_obj_t *page, lv_obj_t **left, lv_obj_t **right)
{
    for (int i = 0; i < 2; i++) {
        lv_obj_t *col = ui_box(page);
        lv_obj_set_size(col, UI_COL_W, UI_PAGE_H - 2 * UI_PAD);
        lv_obj_set_pos(col, UI_PAD + i * (UI_COL_W + UI_GAP), UI_PAD);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col, UI_GAP, 0);
        *(i == 0 ? left : right) = col;
    }
}

lv_obj_t *ui_list_card(lv_obj_t *col)
{
    lv_obj_t *c = ui_card(col);
    lv_obj_set_width(c, lv_pct(100));
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(c, UI_PAD + 4, 0);
    lv_obj_set_style_pad_ver(c, 14, 0);
    return c;
}

lv_obj_t *ui_row(lv_obj_t *card, const char *name, lv_obj_t **row_out)
{
    lv_obj_t *row = ui_box(card);
    lv_obj_set_size(row, lv_pct(100), 76);
    lv_obj_align(ui_label(row, &am_font_28, UI_C_MUTED, name), LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *val = ui_label(row, &am_font_28, UI_C_TEXT, "");
    lv_obj_align(val, LV_ALIGN_RIGHT_MID, 0, 0);
    if (row_out) {
        *row_out = row;
    }
    return val;
}

lv_obj_t *ui_nav_row(lv_obj_t *card, const char *name, lv_event_cb_t cb)
{
    lv_obj_t *row;
    lv_obj_t *val = ui_row(card, name, &row);
    lv_obj_set_style_radius(row, 16, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(ui_label(row, &am_font_22, UI_C_DIM, LV_SYMBOL_RIGHT), LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_align(val, LV_ALIGN_RIGHT_MID, -34, 0);
    lv_obj_set_size(val, 300, lv_font_get_line_height(&am_font_28));
    lv_label_set_long_mode(val, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, 0);
    return val;
}

/* ── 数值滚动 ── */
static void num_show(ui_num_t *n, float v)
{
    char buf[16];
    n->shown = v;
    ui_fmt_value(buf, sizeof(buf), v, n->decimals);
    ui_set_text(n->label, buf);
}

static void num_exec(void *var, int32_t t)
{
    ui_num_t *n = var;
    num_show(n, n->from + (n->to - n->from) * (float)t / 1024.f);
}

void ui_num_init(ui_num_t *n, lv_obj_t *label, uint8_t decimals)
{
    memset(n, 0, sizeof(*n));
    n->label = label;
    n->decimals = decimals;
    lv_label_set_text(label, "--");
}

void ui_num_set(ui_num_t *n, float v, bool valid)
{
    if (!valid || v != v) {
        if (n->valid || !n->inited) {
            lv_anim_delete(n, num_exec);
            n->valid = false;
            n->inited = true;
            ui_set_text(n->label, "--");
        }
        return;
    }
    if (!n->valid) { /* 从无到有：直接显示 */
        n->valid = true;
        n->inited = true;
        n->to = v;
        num_show(n, v);
        return;
    }
    char a[16], b[16];
    ui_fmt_value(a, sizeof(a), n->to, n->decimals);
    ui_fmt_value(b, sizeof(b), v, n->decimals);
    if (strcmp(a, b) == 0) {
        return;
    }
    n->from = n->shown;
    n->to = v;
    lv_anim_t an;
    lv_anim_init(&an);
    lv_anim_set_var(&an, n);
    lv_anim_set_exec_cb(&an, num_exec);
    lv_anim_set_values(&an, 0, 1024);
    lv_anim_set_duration(&an, 450);
    lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
    lv_anim_start(&an);
}

/* ── 颜色渐变 ── */
static void color_exec(void *var, int32_t t)
{
    ui_color_t *c = var;
    c->apply(c->obj, lv_color_mix(c->to, c->from, (uint8_t)t));
}

void ui_color_init(ui_color_t *c, lv_obj_t *obj, ui_color_apply_t apply)
{
    c->obj = obj;
    c->apply = apply;
    c->inited = false;
}

void ui_color_set(ui_color_t *c, lv_color_t target)
{
    if (!c->inited) {
        c->inited = true;
        c->from = c->to = target;
        c->apply(c->obj, target);
        return;
    }
    if (lv_color_eq(c->to, target)) {
        return;
    }
    /* 从动画进行到一半的当前颜色出发并不值得多记一个状态：直接从上一个目标色过渡 */
    c->from = c->to;
    c->to = target;
    lv_anim_t an;
    lv_anim_init(&an);
    lv_anim_set_var(&an, c);
    lv_anim_set_exec_cb(&an, color_exec);
    lv_anim_set_values(&an, 0, 255);
    lv_anim_set_duration(&an, UI_ANIM_SLOW);
    lv_anim_start(&an);
}

void ui_apply_bg(lv_obj_t *obj, lv_color_t c)
{
    lv_obj_set_style_bg_color(obj, c, 0);
}

void ui_apply_text(lv_obj_t *obj, lv_color_t c)
{
    lv_obj_set_style_text_color(obj, c, 0);
}

void ui_apply_arc(lv_obj_t *obj, lv_color_t c)
{
    lv_obj_set_style_arc_color(obj, c, LV_PART_INDICATOR);
}

/* ── 提示条 ── */
static void opa_exec(void *obj, int32_t v)
{
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void toast_out_exec(void *obj, int32_t v)
{
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

static void delete_on_done(lv_anim_t *a)
{
    lv_obj_delete(a->var);
}

/* 当前显示的提示。删除时清空：只靠 lv_obj_is_valid() 判断不可靠，
 * 旧提示的内存可能已被新控件（例如 Wi-Fi 面板）复用，会误删别的东西。 */
static lv_obj_t *s_toast;

bool ui_toast_shown(void)
{
    return s_toast != NULL;
}

static void toast_deleted_cb(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == s_toast) {
        s_toast = NULL;
    }
}

void ui_toast(const char *text)
{
    if (s_toast) {
        lv_obj_delete(s_toast);
    }
    lv_obj_t *t = ui_box(lv_layer_top());
    s_toast = t;
    lv_obj_add_event_cb(t, toast_deleted_cb, LV_EVENT_DELETE, NULL);
    lv_obj_set_style_bg_color(t, UI_C_TEXT, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(t, 36, 0);
    lv_obj_set_style_pad_ver(t, 18, 0);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);
    ui_label(t, &am_font_28, UI_C_BG, text);
    lv_obj_align(t, LV_ALIGN_BOTTOM_MID, UI_RAIL_W / 2, -40);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, t);
    lv_anim_set_exec_cb(&a, opa_exec);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_duration(&a, UI_ANIM_FAST);
    lv_anim_start(&a);

    lv_anim_init(&a);
    lv_anim_set_var(&a, t);
    lv_anim_set_exec_cb(&a, toast_out_exec);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&a, UI_ANIM_MED);
    lv_anim_set_delay(&a, 1800);
    lv_anim_set_early_apply(&a, false);
    lv_anim_set_completed_cb(&a, delete_on_done);
    lv_anim_start(&a);
}

/* ── 底部滑入面板 ── */
#define SHEET_HEAD_H 104

static void sheet_close_cb(lv_event_t *e)
{
    ui_sheet_close(lv_event_get_user_data(e));
}

lv_obj_t *ui_sheet_open(const char *title)
{
    lv_obj_t *sheet = ui_box(lv_screen_active());
    lv_obj_set_size(sheet, UI_W, UI_H);
    lv_obj_set_pos(sheet, 0, 0);
    lv_obj_set_style_bg_color(sheet, UI_C_BG, 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE | UI_FLAG_SHEET); /* 挡住下面的页面 */
    /* 顶边一道细线：滑动时和下面同色的页面分得开 */
    lv_obj_set_style_border_side(sheet, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(sheet, 2, 0);
    lv_obj_set_style_border_color(sheet, UI_C_LINE, 0);

    lv_obj_t *ttl = ui_label(sheet, &am_font_36, UI_C_TEXT, title);
    lv_obj_align(ttl, LV_ALIGN_TOP_LEFT, UI_PAD + 8, 30);

    lv_obj_t *content = ui_box(sheet);
    lv_obj_set_size(content, UI_W, UI_H - SHEET_HEAD_H);
    lv_obj_set_pos(content, 0, SHEET_HEAD_H);

    lv_obj_t *x = ui_box(sheet);
    lv_obj_set_size(x, 72, 72);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, -UI_PAD, 16);
    lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(x, UI_C_CARD, 0);
    lv_obj_set_style_bg_opa(x, LV_OPA_COVER, 0);
    ui_make_pressable(x);
    lv_obj_center(ui_label(x, &am_font_28, UI_C_MUTED, LV_SYMBOL_CLOSE));
    lv_obj_add_event_cb(x, sheet_close_cb, LV_EVENT_CLICKED, content);

    lv_obj_t *head = ui_box(sheet);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(head, 16, 0);
    lv_obj_align(head, LV_ALIGN_TOP_RIGHT, -(UI_PAD + 72 + 16), 16);
    lv_obj_set_height(head, 72);

    ui_fx_sheet_in(sheet);
    return content;
}

lv_obj_t *ui_sheet_header(lv_obj_t *content)
{
    return lv_obj_get_child(lv_obj_get_parent(content), -1);
}

void ui_sheet_close(lv_obj_t *content)
{
    lv_obj_t *sheet = lv_obj_get_parent(content);
    if (!lv_obj_has_flag(sheet, UI_FLAG_SHEET)) {
        return; /* 已经在关 */
    }
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_CLICKABLE);
    /* 上面还压着别的面板（例如密码键盘）时，这一层看不见，直接删掉 */
    lv_obj_t *scr = lv_obj_get_parent(sheet);
    bool top = true;
    for (int32_t i = lv_obj_get_index(sheet) + 1; i < (int32_t)lv_obj_get_child_count(scr); i++) {
        lv_obj_t *o = lv_obj_get_child(scr, i);
        if (lv_obj_has_flag(o, UI_FLAG_SHEET) && !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
            top = false;
        }
    }
    if (!top) {
        lv_obj_remove_flag(sheet, UI_FLAG_SHEET);
        lv_obj_add_flag(sheet, LV_OBJ_FLAG_HIDDEN);
        lv_obj_delete_async(sheet);
        return;
    }
    lv_obj_remove_flag(sheet, UI_FLAG_SHEET);
    ui_fx_sheet_out(sheet);
}

/* ── 文本输入 ── */
typedef struct {
    ui_text_done_t done;
    void *user_data;
    lv_obj_t *content;
    lv_obj_t *ta;
    bool closing;
} text_ctx_t;

static void text_kb_cb(lv_event_t *e)
{
    text_ctx_t *c = lv_event_get_user_data(e);
    if (c->closing) {
        return;
    }
    c->closing = true;
    if (lv_event_get_code(e) == LV_EVENT_READY && c->done) {
        c->done(lv_textarea_get_text(c->ta), c->user_data);
    }
    ui_sheet_close(c->content);
}

static void text_free_cb(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

void ui_text_input(const char *title, const char *hint, const char *initial, int max_len, ui_text_done_t done,
                   void *user_data)
{
    text_ctx_t *c = lv_malloc(sizeof(*c));
    if (!c) {
        return;
    }
    c->done = done;
    c->user_data = user_data;
    c->closing = false;
    c->content = ui_sheet_open(title);
    lv_obj_add_event_cb(c->content, text_free_cb, LV_EVENT_DELETE, c);

    c->ta = lv_textarea_create(c->content);
    lv_obj_set_size(c->ta, UI_W - 2 * UI_PAD, 84);
    lv_obj_align(c->ta, LV_ALIGN_TOP_MID, 0, 0);
    lv_textarea_set_one_line(c->ta, true);
    lv_textarea_set_max_length(c->ta, (uint32_t)max_len);
    lv_textarea_set_text(c->ta, initial ? initial : "");
    lv_obj_set_style_bg_color(c->ta, UI_C_CARD, 0);
    lv_obj_set_style_border_color(c->ta, UI_C_ACCENT, 0);
    lv_obj_set_style_border_width(c->ta, 2, 0);
    lv_obj_set_style_radius(c->ta, 20, 0);
    lv_obj_set_style_text_color(c->ta, UI_C_TEXT, 0);
    lv_obj_set_style_pad_all(c->ta, 22, 0);
    lv_obj_add_state(c->ta, LV_STATE_FOCUSED);
    if (hint && hint[0]) {
        lv_obj_align(ui_label(c->content, &am_font_28, UI_C_MUTED, hint), LV_ALIGN_TOP_LEFT, UI_PAD + 8, 100);
    }

    lv_obj_t *kb = lv_keyboard_create(c->content);
    lv_obj_set_size(kb, UI_W, 440);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(kb, UI_C_BG, 0);
    lv_obj_set_style_pad_all(kb, 8, 0);
    lv_obj_set_style_pad_gap(kb, 8, 0);
    lv_obj_set_style_bg_color(kb, UI_C_CARD, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, UI_C_LINE, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(kb, UI_C_CARD_PR, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(kb, UI_C_TEXT, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, 14, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(kb, 0, LV_PART_ITEMS);
    lv_keyboard_set_textarea(kb, c->ta);
    lv_obj_add_event_cb(kb, text_kb_cb, LV_EVENT_READY, c);
    lv_obj_add_event_cb(kb, text_kb_cb, LV_EVENT_CANCEL, c);
}
