/* 首页：左边综合空气质量环，右边 2×3 六张指标卡片。点卡片进入该指标的趋势。 */
#include "ui_internal.h"

#define N_CARDS 6
#define HERO_W 400
#define HERO_H (UI_PAGE_H - 2 * UI_PAD)
#define ARC_D 336
#define GRID_X (UI_PAD + HERO_W + UI_GAP)
#define CARD_W ((UI_PAGE_W - GRID_X - UI_PAD - UI_GAP) / 2)
#define CARD_H ((HERO_H - 2 * UI_GAP) / 3)

static const am_metric_t s_card_metric[N_CARDS] = {AM_M_PM25, AM_M_CO2, AM_M_TEMP, AM_M_RH, AM_M_VOC, AM_M_NOX};

static struct {
    lv_obj_t *arc, *lvl, *hint;
    ui_color_t arc_col, lvl_col;
    int arc_target;
    struct {
        lv_obj_t *dot;
        ui_num_t num;
        ui_color_t col;
    } card[N_CARDS];
} h;

static void arc_exec(void *arc, int32_t v)
{
    lv_arc_set_value(arc, v);
}

static void card_click_cb(lv_event_t *e)
{
    am_ui_show_trend((am_metric_t)(intptr_t)lv_event_get_user_data(e), -1, true);
}

void ui_home_create(lv_obj_t *page)
{
    /* 质量环 */
    lv_obj_t *hero = ui_card(page);
    lv_obj_set_size(hero, HERO_W, HERO_H);
    lv_obj_set_pos(hero, UI_PAD, UI_PAD);
    h.arc = lv_arc_create(hero);
    lv_obj_set_size(h.arc, ARC_D, ARC_D);
    lv_obj_align(h.arc, LV_ALIGN_CENTER, 0, 10);
    lv_arc_set_rotation(h.arc, 135);
    lv_arc_set_bg_angles(h.arc, 0, 270);
    lv_arc_set_range(h.arc, 0, 100);
    lv_arc_set_value(h.arc, 0);
    lv_obj_remove_style(h.arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(h.arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(h.arc, 22, LV_PART_MAIN);
    lv_obj_set_style_arc_width(h.arc, 22, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(h.arc, g_ui_pal.dark ? UI_C_CARD_PR : UI_C_LINE, LV_PART_MAIN); /* 轨道比卡片底色深一档 */
    lv_obj_set_style_arc_rounded(h.arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(h.arc, true, LV_PART_INDICATOR);
    h.arc_target = -1;

    h.lvl = ui_label(hero, &am_font_lvl_96, UI_C_DIM, "--");
    lv_obj_align_to(h.lvl, h.arc, LV_ALIGN_CENTER, 0, -14);
    h.hint = ui_label(hero, &am_font_28, UI_C_MUTED, "");
    lv_obj_align_to(h.hint, h.arc, LV_ALIGN_CENTER, 0, 84);

    ui_color_init(&h.arc_col, h.arc, ui_apply_arc);
    ui_color_init(&h.lvl_col, h.lvl, ui_apply_text);

    /* 卡片 */
    for (int i = 0; i < N_CARDS; i++) {
        am_metric_t m = s_card_metric[i];
        const am_metric_info_t *info = am_metric_info(m);
        lv_obj_t *c = ui_card(page);
        lv_obj_set_size(c, CARD_W, CARD_H);
        lv_obj_set_pos(c, GRID_X + (i % 2) * (CARD_W + UI_GAP), UI_PAD + (i / 2) * (CARD_H + UI_GAP));
        ui_make_pressable(c);
        lv_obj_add_event_cb(c, card_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)m);

        lv_obj_align(ui_label(c, &am_font_28, UI_C_MUTED, ui_metric_name(m)), LV_ALIGN_TOP_LEFT, 4, 0);

        h.card[i].dot = ui_box(c);
        lv_obj_set_size(h.card[i].dot, 16, 16);
        lv_obj_set_style_radius(h.card[i].dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(h.card[i].dot, LV_OPA_COVER, 0);
        lv_obj_align(h.card[i].dot, LV_ALIGN_TOP_RIGHT, -4, 10);
        ui_color_init(&h.card[i].col, h.card[i].dot, ui_apply_bg);

        lv_obj_t *row = ui_box(c);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_style_pad_column(row, 10, 0);
        lv_obj_align(row, LV_ALIGN_BOTTOM_LEFT, 4, 4);
        lv_obj_t *val = ui_label(row, &am_font_num_56, UI_C_TEXT, "--");
        ui_num_init(&h.card[i].num, val, info->decimals);
        lv_obj_t *unit = ui_label(row, &am_font_22, UI_C_MUTED, info->unit);
        lv_obj_set_style_translate_y(unit, -9, 0);
    }
}

void ui_home_update(const ui_status_t *st)
{
    const am_values_t *v = &st->app.values;
    am_metric_t worst = AM_M_COUNT;
    am_level_t lvl = am_level_overall(v, &worst);
    int score = am_score_overall(v);
    if (score < 0) {
        score = 0;
    }
    if (score != h.arc_target) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, h.arc);
        lv_anim_set_exec_cb(&a, arc_exec);
        lv_anim_set_values(&a, lv_arc_get_value(h.arc), score);
        lv_anim_set_duration(&a, UI_ANIM_SLOW);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        h.arc_target = score;
    }
    ui_color_set(&h.arc_col, ui_level_color(lvl));
    ui_color_set(&h.lvl_col, ui_level_color(lvl));
    ui_set_text(h.lvl, ui_level_text(lvl));
    lv_obj_align_to(h.lvl, h.arc, LV_ALIGN_CENTER, 0, -14);

    /* 环下面只在需要解释时才出字：没数据时说明原因，不够好时点出是哪一项拖了后腿；
     * 有传感器故障时分级缺了一项，不能让人以为一切正常 */
    const char *hint = "";
    char fault[40] = "";
    for (int i = 0; i < AM_SENSOR_COUNT && !fault[0]; i++) {
        const char *text;
        if (ui_sensor_state(st, (am_sensor_id_t)i, &text, NULL)) {
            snprintf(fault, sizeof(fault), "%s %s", ui_sensor_model((am_sensor_id_t)i), text);
        }
    }
    if (st->app.bus_fault) {
        hint = "传感器总线故障";
    } else if (lvl != AM_LVL_GOOD && lvl != AM_LVL_UNKNOWN && worst < AM_M_COUNT) {
        hint = ui_metric_name(worst);
    } else if (fault[0]) {
        hint = fault;
    } else if (lvl == AM_LVL_UNKNOWN) {
        hint = "传感器预热中";
    }
    ui_set_text(h.hint, hint);
    lv_obj_align_to(h.hint, h.arc, LV_ALIGN_CENTER, 0, 84);

    for (int i = 0; i < N_CARDS; i++) {
        am_metric_t m = s_card_metric[i];
        bool ok = (v->valid & AM_BIT(m)) != 0;
        ui_num_set(&h.card[i].num, v->v[m], ok);
        ui_color_set(&h.card[i].col, ui_level_color(ok ? am_level_of(m, v->v[m]) : AM_LVL_UNKNOWN));
    }
}
