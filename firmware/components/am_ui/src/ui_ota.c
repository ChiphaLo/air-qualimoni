/* 固件升级面板：在线（GitHub）、存储卡、局域网三个来源。写入、校验和退回都在后台（ui_backend_ota_*），
 * 面板关掉也不影响进行中的升级，结果用提示条告诉用户。 */
#include "ui_internal.h"

#define ROW_H 104
#define VAL_X 190
#define BTN_W 200
#define CONFIRM_MS 3000 /* 防误触：这段时间内再按一次才真的安装 */

static struct {
    lv_obj_t *content;
    lv_obj_t *ver, *val[UI_OTA_SRC_COUNT], *btn[UI_OTA_SRC_COUNT], *btn_lbl[UI_OTA_SRC_COUNT];
    lv_obj_t *bar, *msg;
    lv_timer_t *confirm;
    int armed; /* 等第二下确认的来源，-1 = 没有 */
} o;

/* 面板开不开都要记着，用来发现变化 */
static uint32_t s_fail_seq;
static ui_ota_state_t s_state;

static void refresh(const ui_status_t *st);

static void disarm(void)
{
    o.armed = -1;
    lv_timer_pause(o.confirm);
}

static void confirm_timeout_cb(lv_timer_t *t)
{
    (void)t;
    disarm();
    refresh(ui_status());
}

/* 这个来源现在能不能直接安装 */
static bool installable(const ui_ota_t *t, int src)
{
    return (src == UI_OTA_ONLINE && t->online.state == UI_OTA_PKG_READY && t->online.newer) ||
           (src == UI_OTA_SD && t->sd.state == UI_OTA_PKG_READY);
}

static void btn_cb(lv_event_t *e)
{
    const int src = (int)(intptr_t)lv_event_get_user_data(e);
    const ui_status_t *st = ui_status();
    if (st->ota.state != UI_OTA_IDLE) {
        return;
    }
    if (src == UI_OTA_LAN) {
        if (!st->ota.lan_on && st->wifi != UI_WIFI_CONNECTED) {
            ui_toast("未联网");
            return;
        }
        ui_backend_ota_lan(!st->ota.lan_on);
    } else if (!installable(&st->ota, src)) {
        ui_backend_ota_check();
    } else if (o.armed != src) {
        o.armed = src;
        lv_timer_reset(o.confirm);
        lv_timer_resume(o.confirm);
    } else {
        disarm();
        ui_backend_ota_start((ui_ota_src_t)src);
    }
    refresh(st);
}

static void pkg_text(const ui_status_t *st, int src, char *buf, size_t cap)
{
    const ui_ota_pkg_t *p = src == UI_OTA_SD ? &st->ota.sd : &st->ota.online;
    switch (p->state) {
    case UI_OTA_PKG_READY:
        if (src == UI_OTA_SD) {
            snprintf(buf, cap, "firmware.bin  %s", p->ver);
        } else if (p->newer) {
            snprintf(buf, cap, "有新版本 %s", p->ver);
        } else {
            snprintf(buf, cap, "已是最新");
        }
        break;
    case UI_OTA_PKG_NONE:
        snprintf(buf, cap, "%s", src == UI_OTA_ONLINE   ? "还没有发布固件"
                                 : st->app.store_ok ? "没有 firmware.bin"
                                                    : "未检测到");
        break;
    case UI_OTA_PKG_ERROR:
        snprintf(buf, cap, "%s", p->err);
        break;
    default:
        snprintf(buf, cap, "正在检查");
        break;
    }
}

static void btn_set(int src, const char *text, bool enabled)
{
    ui_set_text(o.btn_lbl[src], text);
    lv_obj_set_style_text_color(o.btn_lbl[src], enabled ? UI_C_ACCENT : UI_C_DIM, 0);
}

static void refresh(const ui_status_t *st)
{
    const ui_ota_t *t = &st->ota;
    const bool idle = t->state == UI_OTA_IDLE;
    char buf[96];
    if (t->rolled_back[0]) {
        snprintf(buf, sizeof(buf), "%s（%s 没能正常启动，已退回）", st->fw_version, t->rolled_back);
    } else {
        snprintf(buf, sizeof(buf), "%s", st->fw_version);
    }
    ui_set_text(o.ver, buf);

    for (int i = UI_OTA_ONLINE; i <= UI_OTA_SD; i++) {
        pkg_text(st, i, buf, sizeof(buf));
        ui_set_text(o.val[i], buf);
        const bool can = installable(t, i);
        btn_set(i, can ? (o.armed == i ? "再按一次" : "安装") : "检查", idle);
    }
    /* 卡只在开机时挂载，没有可装的文件就不用按钮 */
    lv_obj_set_flag(o.btn[UI_OTA_SD], LV_OBJ_FLAG_HIDDEN, !installable(t, UI_OTA_SD));

    if (t->lan_on) {
        snprintf(buf, sizeof(buf), "http://%s    验证码 %s", st->ip, t->lan_code);
    } else {
        snprintf(buf, sizeof(buf), "用电脑或手机的浏览器上传");
    }
    ui_set_text(o.val[UI_OTA_LAN], buf);
    btn_set(UI_OTA_LAN, t->lan_on ? "关闭" : "打开", idle);

    lv_obj_set_flag(o.bar, LV_OBJ_FLAG_HIDDEN, idle);
    if (!idle) {
        lv_bar_set_value(o.bar, t->percent, LV_ANIM_ON);
    }
    if (t->state == UI_OTA_DONE) {
        snprintf(buf, sizeof(buf), "升级完成，正在重启");
    } else if (!idle && t->percent == 0) {
        snprintf(buf, sizeof(buf), "准备中");
    } else if (!idle) {
        snprintf(buf, sizeof(buf), "正在升级 %u%%", (unsigned)t->percent);
    } else {
        buf[0] = '\0';
    }
    ui_set_text(o.msg, buf);
}

void ui_ota_update(const ui_status_t *st)
{
    const ui_ota_t *t = &st->ota;
    if (t->fail_seq != s_fail_seq) {
        char buf[80];
        s_fail_seq = t->fail_seq;
        snprintf(buf, sizeof(buf), "升级失败：%s", t->err);
        ui_toast(buf);
    }
    if (t->state != s_state) {
        s_state = t->state;
        if (t->state == UI_OTA_DONE && !o.content) {
            ui_toast("升级完成，正在重启");
        }
    }
    if (o.content) {
        refresh(st);
    }
}

static void deleted_cb(lv_event_t *e)
{
    (void)e;
    lv_timer_delete(o.confirm);
    memset(&o, 0, sizeof(o));
    ui_backend_ota_lan(false);
}

void ui_ota_open(void)
{
    static const char *const names[UI_OTA_SRC_COUNT] = {"在线", "存储卡", "局域网"};
    if (o.content) {
        return;
    }
    o.content = ui_sheet_open("固件升级");
    lv_obj_add_event_cb(o.content, deleted_cb, LV_EVENT_DELETE, NULL);
    o.confirm = lv_timer_create(confirm_timeout_cb, CONFIRM_MS, NULL);
    disarm();

    lv_obj_t *card = ui_list_card(o.content);
    lv_obj_set_width(card, UI_W - 2 * UI_PAD);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_t *row;
    o.ver = ui_row(card, "当前版本", &row);
    lv_obj_set_height(row, ROW_H);
    lv_obj_align(o.ver, LV_ALIGN_LEFT_MID, VAL_X, 0);
    for (int i = 0; i < UI_OTA_SRC_COUNT; i++) {
        o.val[i] = ui_row(card, names[i], &row);
        lv_obj_set_height(row, ROW_H);
        lv_obj_align(o.val[i], LV_ALIGN_LEFT_MID, VAL_X, 0);
        o.btn[i] = ui_button(row, "", btn_cb, (void *)(intptr_t)i);
        lv_obj_set_width(o.btn[i], BTN_W);
        lv_obj_align(o.btn[i], LV_ALIGN_RIGHT_MID, 0, 0);
        o.btn_lbl[i] = lv_obj_get_child(o.btn[i], 0);
    }

    o.bar = lv_bar_create(o.content);
    lv_obj_set_size(o.bar, UI_W - 2 * UI_PAD, 12);
    lv_obj_align(o.bar, LV_ALIGN_TOP_MID, 0, 480);
    lv_obj_set_style_bg_color(o.bar, UI_C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o.bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o.bar, UI_C_ACCENT, LV_PART_INDICATOR);
    o.msg = ui_label(o.content, &am_font_28, UI_C_TEXT, "");
    lv_obj_align(o.msg, LV_ALIGN_TOP_MID, 0, 516);

    ui_backend_ota_check();
    refresh(ui_status());
}
