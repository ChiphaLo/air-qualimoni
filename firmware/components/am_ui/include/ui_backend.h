/* 界面与系统之间的唯一接口。固件（main/ui_backend_esp.c）和 PC 模拟器（sim/sim_backend.c）各实现一份。
 * 这些函数都在 LVGL 线程里被调用，必须立即返回，不能做阻塞操作。 */
#pragma once

#include "am_app.h"
#include "am_settings.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { UI_WIFI_IDLE = 0, UI_WIFI_CONNECTING, UI_WIFI_CONNECTED, UI_WIFI_FAILED } ui_wifi_state_t;

/* ── 固件升级 ── */
typedef enum { UI_OTA_ONLINE = 0, UI_OTA_SD, UI_OTA_LAN, UI_OTA_SRC_COUNT } ui_ota_src_t;
typedef enum {
    UI_OTA_IDLE = 0,
    UI_OTA_WRITING, /* 正在接收并写入闪存（刚开始时是在连接 GitHub 或打开文件） */
    UI_OTA_DONE,    /* 已写完并校验通过，约 2 秒后自动重启 */
} ui_ota_state_t;

/* 某个来源里有没有固件 */
typedef enum {
    UI_OTA_PKG_UNKNOWN = 0, /* 还没查过 */
    UI_OTA_PKG_CHECKING,
    UI_OTA_PKG_NONE,
    UI_OTA_PKG_READY, /* 版本号在 ver 里 */
    UI_OTA_PKG_ERROR, /* 原因在 err 里 */
} ui_ota_pkg_state_t;
typedef struct {
    ui_ota_pkg_state_t state;
    bool newer; /* 比正在运行的版本新 */
    char ver[32];
    char err[48];
} ui_ota_pkg_t;

typedef struct {
    ui_ota_state_t state;
    ui_ota_src_t src; /* 正在（或最近一次）升级的来源 */
    uint8_t percent;
    uint32_t fail_seq; /* 每失败一次加 1 */
    char err[48];      /* 最近一次失败的原因 */
    ui_ota_pkg_t online, sd;
    bool lan_on;
    char lan_code[8];     /* 局域网上传的验证码 */
    char rolled_back[32]; /* 上次升级到这个版本后没能正常启动，已退回；空 = 没有 */
} ui_ota_t;

typedef struct {
    am_app_status_t app;
    ui_wifi_state_t wifi;
    int8_t rssi;
    char ssid[33];
    char ip[16];
    int upload_last_status;  /* 最近一次 HTTP 状态码；0 = 还没试过；负数 = 没连上服务器 */
    uint32_t upload_last_ok; /* 最近一次成功的时刻（Unix 秒），0 = 从未成功 */
    uint32_t upload_sent;    /* 本次开机已上传的记录数 */
    const char *fw_version;
    const char *device_id;
    ui_ota_t ota;
} ui_status_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure;
} ui_ap_t;

void ui_backend_get_status(ui_status_t *out);
int ui_backend_get_series(am_metric_t m, uint32_t span_s, float *out, int n);
/* 同一时间段逐条记录的最低 / 最高 / 平均 */
void ui_backend_get_stats(am_metric_t m, uint32_t span_s, int n, am_stats_t *out);

void ui_backend_get_settings(am_settings_t *out);
/* 保存并立即生效（Wi-Fi、上传、校准等有变化时由后台各自处理） */
void ui_backend_apply_settings(const am_settings_t *in);

/* 立即设置背光，0 = 关闭；不保存 */
void ui_backend_set_backlight(uint8_t percent);
void ui_backend_fan_clean(void);
/* 按 target_ppm 校准 CO₂（异步；结果看 ui_status_t.app.co2_frc） */
void ui_backend_co2_calibrate(uint16_t target_ppm);
/* 保存设置和时间后重启整机（在后台进行，调用后几百毫秒内重启） */
void ui_backend_restart(void);

/* 固件升级，都是异步的，进展看 ui_status_t.ota。同一时刻只会有一个来源在写。 */
void ui_backend_ota_check(void);            /* 查 GitHub 上有没有新固件，并看看存储卡上有没有固件文件 */
void ui_backend_ota_start(ui_ota_src_t src); /* 从 GitHub 或存储卡升级 */
void ui_backend_ota_lan(bool on);           /* 打开或关闭局域网上传页；正在上传时会等传完再关 */

/* 开始一次异步扫描；结果用 ui_backend_wifi_scan_result() 轮询：-1 = 还在扫，≥0 = 热点数 */
void ui_backend_wifi_scan(void);
int ui_backend_wifi_scan_result(ui_ap_t *out, int max);

/* 性能记录用：单调递增的微秒时钟；一行日志（串口 / 控制台） */
int64_t ui_backend_time_us(void);
void ui_backend_log(const char *line);

/* ── 合成层（显示驱动提供；不支持时 ui_comp_tex_new 返回 NULL，界面退回用 LVGL 图片做过渡） ──
 * 整屏过渡时，显示驱动直接把"纹理"按块拷进帧缓冲，不经过 LVGL 渲染，也不再逐帧旋转。
 * 纹理是界面上一块 w×h 横屏区域的图像，按面板原生方向存放。规则见 components/fbswap/include/fbswap.h。 */
typedef struct ui_tex ui_tex_t;

typedef struct {
    ui_tex_t *tex;
    int32_t x, y; /* 纹理左上角在界面上的位置 */
} ui_comp_layer_t;

ui_tex_t *ui_comp_tex_new(int32_t w, int32_t h);
void ui_comp_tex_free(ui_tex_t *t);
/* 把最新一帧画面上 (x, y) 起、纹理大小的区域拷进纹理；返回时已拷完 */
bool ui_comp_tex_grab(ui_tex_t *t, int32_t x, int32_t y);
/* 把横屏 RGB565 图（LVGL 截图，尺寸与纹理相同）旋转写进纹理；返回时已写完 */
bool ui_comp_tex_load(ui_tex_t *t, const lv_draw_buf_t *img);
/* 从下一帧起，win 内的画面由 layers（[0] 在最上）拼成，没有纹理盖住的地方填 fill；n = 0 关闭。
 * 只记下状态：调用方要让 LVGL 刷新一帧（作废 win 内的区域）。LVGL 在 win 内画的东西不会显示。 */
void ui_comp_set(const lv_area_t *win, const ui_comp_layer_t *layers, int n, lv_color_t fill);

#ifdef __cplusplus
}
#endif
