/* 用固件里真正的 am_upload_build_json() 生成一批上传数据，交给 test_server.py 发给服务器，
 * 确认两边对协议的理解一致。 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "am_upload.h"

int main(int argc, char **argv)
{
    unsigned long base = argc > 1 ? strtoul(argv[1], NULL, 10) : 1794700800ul;
    am_record_t r[3];
    memset(r, 0, sizeof(r));
    for (int i = 0; i < 3; i++) {
        r[i].ts = (uint32_t)(base + AM_REC_PERIOD_S * (unsigned)i);
        for (int m = 0; m < AM_M_COUNT; m++) {
            r[i].v[m] = 10.f * (float)(m + 1) + (float)i;
        }
        r[i].valid = 0x1FF;
    }
    r[1].valid &= (uint16_t)~AM_BIT(AM_M_CO2); /* CO2 缺测 → null */
    r[2].v[AM_M_TEMP] = NAN;                   /* 标了有效但其实是 NaN → 也应为 null */
    static char buf[4096];
    int n = am_upload_build_json(buf, sizeof(buf), "am-1a2b3c", "0.1.0", r, 3);
    if (n < 0) {
        return 1;
    }
    fwrite(buf, 1, (size_t)n, stdout);
    return 0;
}
