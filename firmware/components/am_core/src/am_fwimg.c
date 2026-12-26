#include "am_fwimg.h"

#include <string.h>

#define DESC_OFF 32 /* 24 + 8 */
#define DESC_MAGIC 0xABCD5432u

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* 定长字段里的字符串：必须在字段内结束 */
static bool field_ok(const uint8_t *p)
{
    return p[0] && memchr(p, 0, 32) != NULL;
}

am_fwimg_err_t am_fwimg_check(const uint8_t head[AM_FWIMG_HEAD], uint16_t chip_id, const char *project, char *version)
{
    const uint8_t *desc = head + DESC_OFF;
    const uint8_t *ver = desc + 16, *proj = desc + 48;
    if (head[0] != 0xE9) {
        return AM_FWIMG_NOT_APP;
    }
    if ((uint16_t)(head[12] | head[13] << 8) != chip_id) {
        return AM_FWIMG_WRONG_CHIP;
    }
    if (le32(desc) != DESC_MAGIC || !field_ok(ver) || !field_ok(proj)) {
        return AM_FWIMG_NOT_APP;
    }
    if (strcmp((const char *)proj, project) != 0) {
        return AM_FWIMG_WRONG_PROJECT;
    }
    if (version) {
        memcpy(version, ver, 32);
    }
    return AM_FWIMG_OK;
}

const char *am_fwimg_err_text(am_fwimg_err_t e)
{
    switch (e) {
    case AM_FWIMG_OK:
        return "";
    case AM_FWIMG_WRONG_CHIP:
        return "不是这款芯片的固件";
    case AM_FWIMG_WRONG_PROJECT:
        return "不是本设备的固件";
    default:
        return "不是固件文件";
    }
}

/* 取下一段数字，*p 移到它后面的点之后；遇到别的字符或结尾后一直给 0 */
static unsigned long next_num(const char **p)
{
    unsigned long v = 0;
    while (**p >= '0' && **p <= '9') {
        if (v < 100000000ul) {
            v = v * 10 + (unsigned long)(**p - '0');
        }
        (*p)++;
    }
    if (**p == '.') {
        (*p)++;
    }
    return v;
}

int am_version_cmp(const char *a, const char *b)
{
    for (int i = 0; i < 4; i++) {
        unsigned long x = next_num(&a), y = next_num(&b);
        if (x != y) {
            return x > y ? 1 : -1;
        }
    }
    return 0;
}

bool am_fw_tag_version(const char *url, char *ver, size_t cap)
{
    static const char mark[] = "/releases/tag/";
    const char *p = strstr(url, mark);
    if (!p) {
        return false;
    }
    p += sizeof(mark) - 1;
    if (*p == 'v') {
        p++;
    }
    const size_t len = strcspn(p, "/?#");
    if (*p < '0' || *p > '9' || len >= cap) {
        return false;
    }
    memcpy(ver, p, len);
    ver[len] = '\0';
    return true;
}
