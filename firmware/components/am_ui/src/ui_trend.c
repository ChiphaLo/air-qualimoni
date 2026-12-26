/* 趋势页：选指标、选时间范围，折线图可按住拖动查看任一时刻的数值。 */
#include <math.h>

#include "ui_internal.h"

#define N_CHIPS 9
#define N_RANGES 3
#define N_XTICK 4 /* 横轴左端起的刻度数，右端固定是"现在" */
#define MAX_POINTS 96
/* 版面：左列指标，右边上方数值与时间范围、中间图表、下方统计 */
#define CHIP_W 168
#define CHIP_H 64
#define CHIP_GAP ((UI_PAGE_H - 2 * UI_PAD - N_CHIPS * CHIP_H) / (N_CHIPS - 1))
#define MAIN_X (UI_PAD + CHIP_W + UI_GAP)
#define MAIN_W (UI_PAGE_W - MAIN_X - UI_PAD)
#define HEAD_H 72
#define SEG_W 420
#define STAT_H 96
#define STAT_Y (UI_PAGE_H - UI_PAD - STAT_H)
#define CARD_Y (UI_PAD + HEAD_H + UI_GAP)
#define CARD_H (STAT_Y - UI_GAP - CARD_Y)
#define TIP_H 44
#define CHART_H (CARD_H - 2 * UI_PAD - TIP_H - 36)

static const am_metric_t s_chip_metric[N_CHIPS] = {AM_M_PM25, AM_M_PM10, AM_M_CO2, AM_M_TEMP, AM_M_RH,
                                                   AM_M_VOC,  AM_M_NOX,  AM_M_PM1, AM_M_PM4};
static const struct {
    uint32_t span_s;
    int points;
    const char *start;
} s_range[N_RANGES] = {{3600, 60, "1 小时前"}, {6 * 3600, 72, "6 小时前"}, {24 * 3600, 96, "24 小时前"}};
static const char *const s_range_map[] = {"1 小时", "6 小时", "24 小时", ""};

static struct {
    am_metric_t metric;
    int range;
    bool dirty, fade_next;
    int tip_idx;
    lv_obj_t *chip[N_CHIPS], *chip_lbl[N_CHIPS];
    lv_obj_t *unit, *tag, *tag_lbl;
    ui_num_t num;
    ui_color_t tag_col;
    lv_obj_t *seg;
    lv_obj_t *chart, *empty, *y_max, *y_min, *x_tick[N_XTICK];
    float y0, y1; /* 纵轴两端，画分级线用 */
    lv_chart_series_t *ser;
    lv_chart_cursor_t *cursor;
    lv_obj_t *tip, *tip_lbl;
    lv_timer_t *tip_timer;
    lv_obj_t *stat[3];
    float data[MAX_POINTS];
    int n;
    uint32_t t_start, bucket_s;
    bool synced;
    uint32_t seen_count, seen_minute;
    int32_t scale;
} t;

static int32_t to_chart(float v)
{
    float s = v * (float)t.scale;
    return (int32_t)(s >= 0.f ? s + 0.5f : s - 0.5f);
}

/* ── 游标 ── */
static void tip_hide_cb(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    t.tip_idx = -1;
    lv_obj_add_flag(t.tip, LV_OBJ_FLAG_HIDDEN);
    lv_chart_set_cursor_point(t.chart, t.cursor, t.ser, LV_CHART_POINT_NONE);
}

static void tip_show(int idx)
{
    /* 落在没有数据的位置时，取最近的有数据的点 */
    int best = -1;
    for (int d = 0; d < t.n && best < 0; d++) {
        if (idx - d >= 0 && !isnan(t.data[idx - d])) {
            best = idx - d;
        } else if (idx + d < t.n && !isnan(t.data[idx + d])) {
            best = idx + d;
        }
    }
    if (best < 0) {
        return;
    }
    const am_metric_info_t *info = am_metric_info(t.metric);
    char val[16], when[24], buf[64];
    ui_fmt_value(val, sizeof(val), t.data[best], info->decimals);
    uint32_t ts = t.t_start + (uint32_t)best * t.bucket_s;
    if (t.synced) {
        ui_fmt_clock(when, sizeof(when), ts, ui_cfg()->tz_min);
    } else {
        unsigned ago = (unsigned)((uint32_t)(t.n - best) * t.bucket_s / 60u);
        snprintf(when, sizeof(when), "%u 分钟前", ago);
    }
    snprintf(buf, sizeof(buf), "%s   %s %s   %s", when, val, info->unit, ui_level_text(am_level_of(t.metric, t.data[best])));
    ui_set_text(t.tip_lbl, buf);

    lv_chart_set_cursor_point(t.chart, t.cursor, t.ser, (uint32_t)best);
    lv_point_t p;
    lv_chart_get_point_pos_by_id(t.chart, t.ser, (uint32_t)best, &p);
    lv_obj_remove_flag(t.tip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_update_layout(t.tip);
    int32_t w = lv_obj_get_width(t.tip);
    int32_t x = lv_obj_get_x(t.chart) + p.x - w / 2;
    int32_t max_x = MAIN_W - 2 * UI_PAD - w;
    lv_obj_set_pos(t.tip, x < 0 ? 0 : (x > max_x ? max_x : x), 0);
    lv_timer_pause(t.tip_timer);
}

static void chart_touch_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        lv_indev_t *indev = lv_indev_active();
        if (!indev || t.n < 2) {
            return;
        }
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        lv_area_t a;
        lv_obj_get_content_coords(t.chart, &a);
        int32_t w = lv_area_get_width(&a);
        int32_t idx = ((p.x - a.x1) * (t.n - 1) + w / 2) / w;
        idx = idx < 0 ? 0 : (idx >= t.n ? t.n - 1 : idx);
        if (idx != t.tip_idx || lv_obj_has_flag(t.tip, LV_OBJ_FLAG_HIDDEN)) { /* 没换点就不重画整张图 */
            t.tip_idx = idx;
            tip_show(idx);
        } else {
            lv_timer_pause(t.tip_timer);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        lv_timer_reset(t.tip_timer);
        lv_timer_resume(t.tip_timer);
    }
}

/* ── 分级线与舒适区间 ──
 * 画在折线下面。分级线是虚线，颜色和右端的字是越过这条线之后的等级 */
static void bounds_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_content_coords(t.chart, &a);
    const int32_t h = lv_area_get_height(&a) - 1;
    const float span = t.y1 - t.y0;
    if (span <= 0.f) {
        return;
    }
    float b[3], lo, hi;
    if (am_level_comfort(t.metric, &lo, &hi)) {
        lo = lo < t.y0 ? t.y0 : lo;
        hi = hi > t.y1 ? t.y1 : hi;
        if (lo < hi) {
            lv_draw_rect_dsc_t d;
            lv_draw_rect_dsc_init(&d);
            d.bg_color = UI_C_GOOD;
            d.bg_opa = 22;
            lv_area_t r = {a.x1, a.y2 - (int32_t)((hi - t.y0) / span * (float)h), a.x2,
                           a.y2 - (int32_t)((lo - t.y0) / span * (float)h)};
            lv_draw_rect(layer, &d, &r);
        }
        return;
    }
    if (!am_level_bounds(t.metric, b)) {
        return;
    }
    for (int i = 0; i < 3; i++) {
        if (b[i] <= t.y0 || b[i] >= t.y1) {
            continue;
        }
        const am_level_t lvl = (am_level_t)(AM_LVL_FAIR + i);
        const int32_t y = a.y2 - (int32_t)((b[i] - t.y0) / span * (float)h);
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.color = ui_level_color(lvl);
        d.width = 2;
        d.opa = LV_OPA_70;
        d.dash_width = 10;
        d.dash_gap = 10;
        d.p1.x = a.x1;
        d.p2.x = a.x2;
        d.p1.y = d.p2.y = y;
        lv_draw_line(layer, &d);
        lv_draw_label_dsc_t l;
        lv_draw_label_dsc_init(&l);
        l.font = &am_font_22;
        l.color = UI_C_MUTED;
        l.align = LV_TEXT_ALIGN_RIGHT;
        l.text = ui_level_text(lvl);
        const int32_t lh = lv_font_get_line_height(&am_font_22);
        lv_area_t r = {a.x2 - 80, y - lh - 2, a.x2 - 4, y - 3};
        if (r.y1 < a.y1) { /* 离顶边太近就写在线下面 */
            r.y1 = y + 3;
            r.y2 = r.y1 + lh;
        }
        lv_draw_label(layer, &l, &r);
    }
}

/* ── 数据 ── */
static void line_opa_exec(void *chart, int32_t v)
{
    lv_obj_set_style_line_opa(chart, (lv_opa_t)v, LV_PART_ITEMS);
}

static void reload(const ui_status_t *st, bool animate)
{
    const am_metric_info_t *info = am_metric_info(t.metric);
    t.n = s_range[t.range].points;
    t.bucket_s = s_range[t.range].span_s / (uint32_t)t.n;
    t.synced = st->app.time_synced;
    t.t_start = (st->app.epoch / t.bucket_s + 1u) * t.bucket_s - s_range[t.range].span_s;
    int filled = ui_backend_get_series(t.metric, s_range[t.range].span_s, t.data, t.n);

    float lo = 0.f, hi = 0.f;
    int cnt = 0;
    for (int i = 0; i < t.n; i++) {
        float v = t.data[i];
        if (isnan(v)) {
            continue;
        }
        lo = (cnt == 0 || v < lo) ? v : lo;
        hi = (cnt == 0 || v > hi) ? v : hi;
        cnt++;
    }

    char buf[16];
    am_stats_t s; /* 最低、最高取自逐条记录：曲线每段是平均，24 小时一段 15 分钟，会漏掉短时的尖峰 */
    ui_backend_get_stats(t.metric, s_range[t.range].span_s, t.n, &s);
    if (cnt > 0 && filled > 0 && s.n > 0) {
        ui_fmt_value(buf, sizeof(buf), s.min, info->decimals);
        ui_set_text(t.stat[0], buf);
        ui_fmt_value(buf, sizeof(buf), s.avg, info->decimals);
        ui_set_text(t.stat[1], buf);
        ui_fmt_value(buf, sizeof(buf), s.max, info->decimals);
        ui_set_text(t.stat[2], buf);
        lv_obj_add_flag(t.empty, LV_OBJ_FLAG_HIDDEN);
    } else {
        for (int i = 0; i < 3; i++) {
            ui_set_text(t.stat[i], "--");
        }
        lv_obj_remove_flag(t.empty, LV_OBJ_FLAG_HIDDEN);
        lo = info->axis_min;
        hi = info->axis_min + info->axis_span;
    }

    /* 纵轴：留一成余量；跨度不小于该指标的最小跨度，免得把小波动放大成锯齿 */
    float span = hi - lo;
    float want = span * 1.2f;
    if (want < info->axis_span) {
        want = info->axis_span;
    }
    float y0 = (hi + lo - want) * 0.5f;
    if (y0 < info->axis_min) {
        y0 = info->axis_min;
    }
    float unit = 1.f / (float)t.scale;
    y0 = floorf(y0 / unit) * unit;
    float y1 = ceilf((y0 + want) / unit) * unit;
    t.y0 = y0;
    t.y1 = y1;
    lv_chart_set_point_count(t.chart, (uint32_t)t.n);
    lv_chart_set_axis_range(t.chart, LV_CHART_AXIS_PRIMARY_Y, to_chart(y0), to_chart(y1));
    for (int i = 0; i < t.n; i++) {
        lv_chart_set_series_value_by_id(t.chart, t.ser, (uint32_t)i,
                                        isnan(t.data[i]) ? LV_CHART_POINT_NONE : to_chart(t.data[i]));
    }
    lv_chart_refresh(t.chart);
    ui_fmt_value(buf, sizeof(buf), y1, info->decimals);
    ui_set_text(t.y_max, buf);
    ui_fmt_value(buf, sizeof(buf), y0, info->decimals);
    ui_set_text(t.y_min, buf);
    /* 对过时就标钟点，没对时只在左端写"多久以前" */
    for (int i = 0; i < N_XTICK; i++) {
        if (t.synced) {
            ui_fmt_clock(buf, sizeof(buf), t.t_start + s_range[t.range].span_s / N_XTICK * (uint32_t)i, ui_cfg()->tz_min);
            ui_set_text(t.x_tick[i], buf);
        } else {
            ui_set_text(t.x_tick[i], i == 0 ? s_range[t.range].start : "");
        }
    }

    tip_hide_cb(t.tip_timer);
    if (animate) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, t.chart);
        lv_anim_set_exec_cb(&a, line_opa_exec);
        lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
        lv_anim_set_duration(&a, UI_ANIM_MED);
        lv_anim_start(&a);
    }
}

/* ── 选择 ── */
static void chips_refresh(void)
{
    for (int i = 0; i < N_CHIPS; i++) {
        bool on = s_chip_metric[i] == t.metric;
        lv_obj_set_style_bg_color(t.chip[i], on ? UI_C_ACCENT : UI_C_CARD, 0);
        lv_obj_set_style_text_color(t.chip_lbl[i], on ? UI_C_ON_FILL : UI_C_MUTED, 0);
    }
}

void ui_trend_current(am_metric_t *m, int *range_idx)
{
    *m = t.metric;
    *range_idx = t.range;
}

static void page_deleted_cb(lv_event_t *e)
{
    (void)e;
    lv_timer_delete(t.tip_timer);
    t.tip_timer = NULL;
}

void ui_trend_select(am_metric_t m, int range_idx, bool fade)
{
    if (m >= 0 && m < AM_M_COUNT && m != t.metric) {
        t.metric = m;
        const am_metric_info_t *info = am_metric_info(m);
        t.scale = 1;
        for (int i = 0; i < info->decimals; i++) {
            t.scale *= 10;
        }
        ui_num_init(&t.num, t.num.label, info->decimals);
        ui_set_text(t.unit, info->unit);
        chips_refresh();
        t.dirty = true;
    }
    if (range_idx >= 0 && range_idx < N_RANGES && range_idx != t.range) {
        t.range = range_idx;
        lv_buttonmatrix_set_button_ctrl(t.seg, (uint32_t)range_idx, LV_BUTTONMATRIX_CTRL_CHECKED);
        t.dirty = true;
    }
    if (t.dirty) {
        t.fade_next = fade;
        ui_fx_page_changed(AM_UI_PAGE_TREND); /* 换了指标或时间范围：缓存的趋势页图片作废 */
        ui_trend_update(ui_status(), false);
    }
}

static void chip_cb(lv_event_t *e)
{
    ui_trend_select((am_metric_t)(intptr_t)lv_event_get_user_data(e), -1, true);
}

static void seg_cb(lv_event_t *e)
{
    (void)e;
    ui_trend_select(AM_M_COUNT, (int)lv_buttonmatrix_get_selected_button(t.seg), true);
}

void ui_trend_create(lv_obj_t *page)
{
    t.metric = AM_M_PM25;
    t.range = 0;
    t.scale = 10;
    t.dirty = true;
    t.tip_idx = -1;

    /* 左：指标选择（竖排，一屏放得下全部九项） */
    static const lv_style_prop_t chip_props[] = {LV_STYLE_BG_COLOR, 0};
    static lv_style_transition_dsc_t chip_tr;
    lv_style_transition_dsc_init(&chip_tr, chip_props, lv_anim_path_linear, UI_ANIM_FAST, 0, NULL);
    for (int i = 0; i < N_CHIPS; i++) {
        lv_obj_t *c = ui_box(page);
        t.chip[i] = c;
        lv_obj_set_size(c, CHIP_W, CHIP_H);
        lv_obj_set_pos(c, UI_PAD, UI_PAD + i * (CHIP_H + CHIP_GAP));
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_transition(c, &chip_tr, 0);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(c, chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)s_chip_metric[i]);
        t.chip_lbl[i] = ui_label(c, &am_font_28, UI_C_MUTED, ui_metric_name(s_chip_metric[i]));
        lv_obj_center(t.chip_lbl[i]);
    }

    /* 右上：当前值、等级、时间范围 */
    lv_obj_t *row = ui_box(page);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_height(row, HEAD_H);
    lv_obj_set_pos(row, MAIN_X + 8, UI_PAD - 4);
    lv_obj_t *val = ui_label(row, &am_font_num_56, UI_C_TEXT, "--");
    ui_num_init(&t.num, val, am_metric_info(t.metric)->decimals);
    t.unit = ui_label(row, &am_font_22, UI_C_MUTED, am_metric_info(t.metric)->unit);
    lv_obj_set_style_translate_y(t.unit, -9, 0);

    t.tag = ui_box(row);
    lv_obj_set_style_radius(t.tag, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(t.tag, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(t.tag, 24, 0);
    lv_obj_set_style_pad_ver(t.tag, 6, 0);
    lv_obj_set_style_margin_left(t.tag, 14, 0);
    lv_obj_set_style_translate_y(t.tag, -8, 0);
    t.tag_lbl = ui_label(t.tag, &am_font_28, UI_C_ON_FILL, "--");
    ui_color_init(&t.tag_col, t.tag, ui_apply_bg);

    t.seg = ui_segmented(page, s_range_map, 0);
    lv_obj_set_size(t.seg, SEG_W, HEAD_H);
    lv_obj_set_pos(t.seg, UI_PAGE_W - UI_PAD - SEG_W, UI_PAD);
    lv_obj_add_event_cb(t.seg, seg_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 图表 */
    lv_obj_t *card = ui_card(page);
    lv_obj_set_size(card, MAIN_W, CARD_H);
    lv_obj_set_pos(card, MAIN_X, CARD_Y);

    t.chart = lv_chart_create(card);
    lv_obj_set_size(t.chart, MAIN_W - 2 * UI_PAD, CHART_H);
    lv_obj_set_pos(t.chart, 0, TIP_H);
    lv_chart_set_type(t.chart, LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(t.chart, 5, 0);
    lv_obj_set_style_bg_opa(t.chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(t.chart, 0, 0);
    lv_obj_set_style_pad_all(t.chart, 0, 0);
    lv_obj_set_style_radius(t.chart, 0, 0);
    lv_obj_set_style_line_color(t.chart, UI_C_LINE, LV_PART_MAIN);
    lv_obj_set_style_line_width(t.chart, 2, LV_PART_MAIN);
    lv_obj_set_style_line_width(t.chart, 5, LV_PART_ITEMS);
    lv_obj_set_style_line_rounded(t.chart, true, LV_PART_ITEMS);
    lv_obj_set_style_width(t.chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(t.chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_line_color(t.chart, UI_C_TEXT, LV_PART_CURSOR);
    lv_obj_set_style_line_width(t.chart, 2, LV_PART_CURSOR);
    lv_obj_set_style_width(t.chart, 18, LV_PART_CURSOR);
    lv_obj_set_style_height(t.chart, 18, LV_PART_CURSOR);
    lv_obj_set_style_radius(t.chart, LV_RADIUS_CIRCLE, LV_PART_CURSOR);
    lv_obj_set_style_bg_opa(t.chart, LV_OPA_COVER, LV_PART_CURSOR);
    t.ser = lv_chart_add_series(t.chart, UI_C_ACCENT, LV_CHART_AXIS_PRIMARY_Y);
    t.cursor = lv_chart_add_cursor(t.chart, UI_C_TEXT, LV_DIR_VER);
    /* 在图上横向拖动是移动游标；竖向拖动仍然翻页 */
    lv_obj_add_flag(t.chart, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(t.chart, chart_touch_cb, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(t.chart, bounds_draw_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);

    t.y_max = ui_label(card, &am_font_22, UI_C_MUTED, "");
    lv_obj_set_pos(t.y_max, 0, TIP_H + 4);
    t.y_min = ui_label(card, &am_font_22, UI_C_MUTED, "");
    lv_obj_set_pos(t.y_min, 0, TIP_H + CHART_H - 34);
    for (int i = 0; i < N_XTICK; i++) {
        t.x_tick[i] = ui_label(card, &am_font_22, UI_C_MUTED, "");
        lv_obj_align(t.x_tick[i], LV_ALIGN_BOTTOM_LEFT, i * (MAIN_W - 2 * UI_PAD) / N_XTICK, 4);
    }
    lv_obj_align(ui_label(card, &am_font_22, UI_C_MUTED, "现在"), LV_ALIGN_BOTTOM_RIGHT, 0, 4);
    t.empty = ui_label(card, &am_font_28, UI_C_DIM, "暂无数据");
    lv_obj_align(t.empty, LV_ALIGN_CENTER, 0, 0);

    t.tip = ui_box(card);
    lv_obj_set_style_bg_color(t.tip, UI_C_TEXT, 0);
    lv_obj_set_style_bg_opa(t.tip, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(t.tip, 14, 0);
    lv_obj_set_style_pad_hor(t.tip, 18, 0);
    lv_obj_set_style_pad_ver(t.tip, 6, 0);
    t.tip_lbl = ui_label(t.tip, &am_font_22, UI_C_BG, "");
    lv_obj_add_flag(t.tip, LV_OBJ_FLAG_HIDDEN);
    t.tip_timer = lv_timer_create(tip_hide_cb, 2500, NULL);
    lv_timer_pause(t.tip_timer);
    lv_obj_add_event_cb(page, page_deleted_cb, LV_EVENT_DELETE, NULL);

    /* 最低 / 平均 / 最高 */
    static const char *const stat_name[3] = {"最低", "平均", "最高"};
    const int32_t stat_w = (MAIN_W - 2 * UI_GAP) / 3;
    for (int i = 0; i < 3; i++) {
        lv_obj_t *c = ui_card(page);
        lv_obj_set_size(c, stat_w, STAT_H);
        lv_obj_set_pos(c, MAIN_X + i * (stat_w + UI_GAP), STAT_Y);
        lv_obj_set_style_pad_hor(c, UI_PAD + 4, 0);
        lv_obj_align(ui_label(c, &am_font_22, UI_C_MUTED, stat_name[i]), LV_ALIGN_LEFT_MID, 0, 2);
        t.stat[i] = ui_label(c, &am_font_36, UI_C_TEXT, "--");
        lv_obj_align(t.stat[i], LV_ALIGN_RIGHT_MID, 0, 0);
    }
    chips_refresh();
}

void ui_trend_update(const ui_status_t *st, bool force)
{
    const am_values_t *v = &st->app.values;
    bool ok = (v->valid & AM_BIT(t.metric)) != 0;
    ui_num_set(&t.num, v->v[t.metric], ok);
    am_level_t lvl = ok ? am_level_of(t.metric, v->v[t.metric]) : AM_LVL_UNKNOWN;
    ui_color_set(&t.tag_col, ui_level_color(lvl));
    ui_set_text(t.tag_lbl, ui_level_text(lvl));

    uint32_t minute = st->app.epoch / 60u;
    if (force || t.dirty || st->app.hist_count != t.seen_count || minute != t.seen_minute) {
        bool fade = t.fade_next;
        t.dirty = false;
        t.fade_next = false;
        t.seen_count = st->app.hist_count;
        t.seen_minute = minute;
        reload(st, fade);
    }
}
