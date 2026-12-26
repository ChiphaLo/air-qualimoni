/* PC 模拟器入口。
 *   am_sim [--zoom 80]              打开窗口（1280×720 横屏），鼠标当手指
 *   am_sim --shots <目录>           不开窗口：模拟真机显示链路跑一遍触摸脚本，逐页存 BMP 截图，并做界面检查
 *   am_sim --bench [--k 系数 --k2 系数] [--ppa Mpx/s]
 *                                   不开窗口：跑动画性能脚本，输出每段过渡的帧数、重画面积、渲染耗时与 P4 估算
 * 其它参数： --fb <2|3>     模拟的面板帧缓冲数，默认 3
 *            --nocomp       不提供合成层，过渡走 LVGL 图片（对比用）
 *            --data <目录>  模拟存储卡（CSV 写到这个目录）
 *            --warp <秒>    开机前快进的时间，默认 180（跳过传感器预热） */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "am_ui.h"
#include "sim.h"

static bool s_virtual;
static int64_t s_virtual_ms;
static int64_t s_skip_ms;

static int64_t real_ms(void)
{
#ifdef _WIN32
    static ULONGLONG t0;
    ULONGLONG t = GetTickCount64();
    if (!t0) {
        t0 = t;
    }
    return (int64_t)(t - t0);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

int64_t sim_uptime_ms(void)
{
    return (s_virtual ? s_virtual_ms : real_ms()) + s_skip_ms;
}

void sim_time_use_virtual(void)
{
    s_virtual = true;
}

void sim_time_advance(uint32_t ms)
{
    s_virtual_ms += ms;
}

void sim_time_skip(uint32_t ms)
{
    s_skip_ms += ms;
}

uint32_t sim_start_epoch(void)
{
    return s_virtual ? 1794835800u : (uint32_t)time(NULL);
}

static uint32_t tick_cb(void)
{
    return (uint32_t)sim_uptime_ms();
}

int main(int argc, char **argv)
{
    const char *shots = NULL, *data = NULL;
    int zoom = 80, n_fb = 3;
    bool bench = false;
    double k = 0, k2 = 0, ppa = 35;
    uint32_t warp = 180;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--shots") && i + 1 < argc) {
            shots = argv[++i];
        } else if (!strcmp(argv[i], "--data") && i + 1 < argc) {
            data = argv[++i];
        } else if (!strcmp(argv[i], "--zoom") && i + 1 < argc) {
            zoom = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--warp") && i + 1 < argc) {
            warp = (uint32_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--fb") && i + 1 < argc) {
            n_fb = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--bench")) {
            bench = true;
        } else if (!strcmp(argv[i], "--nocomp")) {
            sim_shot_set_comp(false);
        } else if (!strcmp(argv[i], "--k") && i + 1 < argc) {
            k = atof(argv[++i]);
        } else if (!strcmp(argv[i], "--k2") && i + 1 < argc) {
            k2 = atof(argv[++i]);
        } else if (!strcmp(argv[i], "--ppa") && i + 1 < argc) {
            ppa = atof(argv[++i]);
        } else {
            printf("用法: %s [--zoom 百分比] [--shots 目录 | --bench [--k 系数] [--ppa Mpx/s]] [--fb 2|3] [--data 目录] "
                   "[--warp 秒]\n",
                   argv[0]);
            return 2;
        }
    }
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);

    lv_init();
    lv_tick_set_cb(tick_cb);

    if (shots || bench) {
        sim_time_use_virtual();
        lv_display_t *disp = sim_shot_display_create(n_fb);
        sim_backend_init(data, warp);
        am_ui_init(disp);
        if (bench) {
            return sim_shot_bench(k, k2 > 0 ? k2 : k, ppa) ? 1 : 0;
        }
        return sim_shot_run(shots) ? 1 : 0;
    }

#if defined(_WIN32) && LV_USE_WINDOWS
    lv_display_t *disp = lv_windows_create_display(L"\u7a7a\u6c14\u76d1\u6d4b\u4eea \u6a21\u62df\u5668", 1280, 720,
                                                   zoom < 20 ? 20 : zoom, false, true);
    if (!disp) {
        printf("无法创建窗口\n");
        return 1;
    }
    lv_windows_acquire_pointer_indev(disp);
    sim_backend_init(data, warp);
    am_ui_init(disp);

    /* 用一层黑色遮罩表现背光亮度 */
    lv_obj_t *dim = lv_obj_create(lv_layer_sys());
    lv_obj_remove_style_all(dim);
    lv_obj_set_size(dim, 1280, 720);
    lv_obj_set_style_bg_color(dim, lv_color_black(), 0);
    lv_obj_remove_flag(dim, LV_OBJ_FLAG_CLICKABLE);
    int shown = -1;
    for (;;) {
        uint32_t wait = lv_timer_handler();
        sim_backend_poll();
        int bl = sim_backend_backlight();
        if (bl != shown) {
            shown = bl;
            lv_obj_set_style_bg_opa(dim, (lv_opa_t)((100 - bl) * 235 / 100), 0);
        }
        Sleep(wait > 10 ? 10 : (wait ? wait : 1));
    }
#else
    (void)zoom;
    printf("窗口模式目前只支持 Windows 版（非 VARIANT=bench）；请使用 --shots / --bench\n");
    return 2;
#endif
}
