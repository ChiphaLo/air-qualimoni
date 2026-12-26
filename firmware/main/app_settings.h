/* 设置与少量运行状态的持久化（NVS）。
 * 当前设置在内存里有一份带锁的副本；写闪存只在网络任务里做，界面线程不会被擦写卡住。 */
#pragma once

#include "am_settings.h"
#include "esp_err.h"

/* 初始化 NVS 并读出设置；读不到或版本不符时用默认值。NVS 不可用时返回错误，系统仍可运行（设置不保存）。 */
esp_err_t app_settings_init(void);

void app_settings_get(am_settings_t *out);
/* 只更新内存副本并标记待保存 */
void app_settings_set(const am_settings_t *in);
/* 有改动时写入 NVS；可能耗时几十毫秒 */
void app_settings_flush(void);

#define APP_KEY_TIME "time"     /* 最近一次已校准的时刻，供下次开机估计时间 */
#define APP_KEY_CURSOR "cursor" /* 已上传的最后一条记录的时间戳 */
uint32_t app_state_get_u32(const char *key, uint32_t def);
void app_state_set_u32(const char *key, uint32_t value);
