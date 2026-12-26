/* PC→P4 渲染耗时标定：在 PC 上跑 LVGL 自带的 lv_demo_benchmark（1024×600、RGB565、直接模式、单绘制单元，
 * 与 esp-bsp 给 ESP32-P4 Function EV Board 公布的跑分条件相同），逐场景测每帧渲染耗时，
 * 与 P4 的公布值相除得到系数 k。am_sim --bench --k <k> 用它把模拟器里测得的渲染耗时折算到 P4。
 *
 * 用虚拟时间驱动 LVGL（每轮 +4 ms，刷新周期 16 ms），所以每个场景的帧序列与真机 60 Hz 下一致，
 * 每帧的 CPU 耗时用高精度计时器单独量。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "demos/benchmark/lv_demo_benchmark.h"
#include "lvgl.h"

#define W 1024
#define H 600

static uint16_t s_fb[W * H];
static uint32_t s_vt;
static int64_t s_t0;
static double s_sum[32];
static int s_cnt[32];
static int s_scene;
static uint32_t s_scene_start;

/* esp-bsp（bsp/esp32_p4_function_ev_board/README.md）公布的 LVGL 9.4 跑分，"Render time" 列，单位 ms。
 * 条件：1024×600、RGB565、直接模式 + 防撕裂、1 个绘制单元。没列出的场景为 -1。 */
static const struct {
    const char *name;
    uint32_t ms; /* 场景时长（与 lv_demo_benchmark.c 的 scenes[] 一致） */
    double p4;
} s_scenes[] = {
    {"Empty screen", 3000, 5},          {"Moving wallpaper", 3000, 8},
    {"Single rectangle", 3000, -1},     {"Multiple rectangles", 3000, -1},
    {"Multiple RGB images", 3000, 1},   {"Multiple ARGB images", 3000, -1},
    {"Rotated ARGB images", 3000, -1},  {"Multiple labels", 3000, 11},
    {"Screen sized text", 5000, 66},    {"Multiple arcs", 3000, 15},
    {"Containers", 3000, 3},            {"Containers with overlay", 3000, 30},
    {"Containers with opa", 3000, -1},  {"Containers with opa_layer", 3000, 13},
    {"Containers with scrolling", 5000, 29}, {"Widgets demo", 20000, 47},
};
#define N_SCENES (int)(sizeof(s_scenes) / sizeof(s_scenes[0]))

static int64_t now_us(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) {
        QueryPerformanceFrequency(&f);
    }
    QueryPerformanceCounter(&c);
    return (int64_t)(c.QuadPart * 1000000 / f.QuadPart);
}

static uint32_t tick_cb(void)
{
    return s_vt;
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    lv_display_flush_ready(d);
}

static void ev_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_REFR_START) {
        s_t0 = now_us();
    } else if (code == LV_EVENT_REFR_READY) {
        /* 每个场景开头 400 ms（创建对象、首帧整屏）和结尾 100 ms 不计 */
        uint32_t in = s_vt - s_scene_start;
        if (s_scene < N_SCENES && in > 400 && in + 100 < s_scenes[s_scene].ms) {
            s_sum[s_scene] += (now_us() - s_t0) / 1000.0;
            s_cnt[s_scene]++;
        }
    }
}

static int cmp(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (x > y);
}

int main(void)
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, s_fb, NULL, sizeof(s_fb), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush_cb);
    lv_display_add_event_cb(d, ev_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(d, ev_cb, LV_EVENT_REFR_READY, NULL);

    lv_demo_benchmark();
    uint32_t total = 0;
    for (int i = 0; i < N_SCENES; i++) {
        total += s_scenes[i].ms;
    }
    s_scene_start = 0;
    while (s_vt < total + 200) {
        s_vt += 4;
        /* 场景切换由 demo 的定时器在 scene_time 到点时做，这里按同样的时刻分段 */
        if (s_scene < N_SCENES && s_vt - s_scene_start >= s_scenes[s_scene].ms) {
            s_scene_start += s_scenes[s_scene].ms;
            s_scene++;
        }
        lv_timer_handler();
    }

    printf("%-28s %8s %9s %8s %8s\n", "场景", "帧数", "PC ms/帧", "P4 ms", "P4/PC");
    double k[32];
    int nk = 0;
    for (int i = 0; i < N_SCENES; i++) {
        double pc = s_cnt[i] ? s_sum[i] / s_cnt[i] : 0;
        if (s_scenes[i].p4 > 0 && pc > 0) {
            double r = s_scenes[i].p4 / pc;
            printf("%-28s %8d %9.3f %8.0f %8.1f%s\n", s_scenes[i].name, s_cnt[i], pc, s_scenes[i].p4, r,
                   s_scenes[i].p4 >= 3 ? "" : "  （P4 值太小，不参与）");
            if (s_scenes[i].p4 >= 3) {
                k[nk++] = r;
            }
        } else {
            printf("%-28s %8d %9.3f %8s\n", s_scenes[i].name, s_cnt[i], pc, "-");
        }
    }
    qsort(k, (size_t)nk, sizeof(double), cmp);
    double med = nk ? (nk % 2 ? k[nk / 2] : (k[nk / 2 - 1] + k[nk / 2]) / 2) : 0;
    printf("\n参与标定 %d 个场景：系数 最小 %.1f / 中位 %.1f / 最大 %.1f\n", nk, nk ? k[0] : 0, med, nk ? k[nk - 1] : 0);
    printf("K_MEDIAN=%.1f\nK_MAX=%.1f\n", med, nk ? k[nk - 1] : 0);
    return 0;
}
