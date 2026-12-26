/* 固件升级：在线（GitHub Releases）、存储卡、局域网浏览器上传三个来源，共用同一套写入、校验和退回逻辑。
 *
 * 新固件写进没在运行的那个应用分区，整份校验通过才切换过去；中途断电、断网都不影响正在用的固件。
 * 新固件第一次启动后要运行满 1 分钟且界面正常才会被确认，在那之前复位（包括崩溃重启）就由引导程序退回原来的。 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "ui_backend.h"

void app_ota_init(void);
/* 采集任务每秒调用一次：确认新固件、升级完成后重启 */
void app_ota_tick(bool display_ok);
/* 确认正在运行的固件可用（不再退回）；已经确认过则什么也不做。用户从屏幕上重启时也调用：能点到按键就说明界面正常 */
bool app_ota_confirm(void);
/* 任意线程 */
void app_ota_get(ui_ota_t *out);

/* 存储卡根目录的 firmware.bin：查看 / 安装。在各自的短任务里进行，立即返回 */
void app_ota_sd_probe(void);
void app_ota_sd_install(void); /* 调用前要先 app_ota_claim(UI_OTA_SD) */
/* 局域网上传页（main/app_ota_lan.c） */
void app_ota_lan(bool on);

/* ── 写入流程：claim → open → write… → finish；同一时刻只有一个来源能占用 ──
 * open / write / finish 成功返回 NULL，失败返回原因，这时已经收尾，不用再调用 fail。 */
bool app_ota_claim(ui_ota_src_t src);
const char *app_ota_open(size_t size);
const char *app_ota_write(const void *data, size_t len);
const char *app_ota_finish(void);
const char *app_ota_fail(const char *why); /* 来源自己出错（断网、读卡失败等）时收尾；返回 why */
bool app_ota_busy(void);

/* 来源发布状态用。ver、err 可为 NULL */
void app_ota_publish_pkg(ui_ota_src_t src, ui_ota_pkg_state_t state, const char *ver, const char *err);
void app_ota_publish_lan(bool on, const char *code);
