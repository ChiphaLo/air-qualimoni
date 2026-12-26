/* 固件升级里与平台无关的部分：识别镜像、比较版本、从 GitHub 的发布地址里取版本号。纯 C，固件与主机测试共用。 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 只看镜像开头这么多字节：镜像头 24 + 第一段的段头 8 + 应用描述（esp_app_desc_t）256 */
#define AM_FWIMG_HEAD 288
#define AM_FWIMG_CHIP_P4 18 /* 镜像头里 ESP32-P4 的芯片编号 */

typedef enum {
    AM_FWIMG_OK = 0,
    AM_FWIMG_NOT_APP,       /* 不是 ESP 应用镜像（比如选错了文件，或选了 bootloader） */
    AM_FWIMG_WRONG_CHIP,    /* 别的芯片的固件 */
    AM_FWIMG_WRONG_PROJECT, /* 别的工程的固件 */
} am_fwimg_err_t;

/* 检查镜像开头 AM_FWIMG_HEAD 字节，通过时写出版本号（version 至少 32 字节，可为 NULL） */
am_fwimg_err_t am_fwimg_check(const uint8_t head[AM_FWIMG_HEAD], uint16_t chip_id, const char *project, char *version);
const char *am_fwimg_err_text(am_fwimg_err_t e);

/* 按数字逐段比较 "0.2.10" 这样的版本号：a 比 b 新返回正数，旧返回负数，相同（或只有后缀不同）返回 0 */
int am_version_cmp(const char *a, const char *b);

/* ".../releases/tag/v0.3.0" → "0.3.0"（v 可有可无）。不是发布页地址、版本不是数字开头或放不下时返回 false */
bool am_fw_tag_version(const char *url, char *ver, size_t cap);

#ifdef __cplusplus
}
#endif
