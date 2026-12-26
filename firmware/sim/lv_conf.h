/* PC 模拟器用的 LVGL 配置。只写与默认值不同的项，其余由 lv_conf_internal.h 取默认值。
 * 与固件保持一致的地方：16 位色、C 库内存与字符串函数。 */
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_DEPTH 16

#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB

#define LV_DEF_REFR_PERIOD 16

#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

#define LV_FONT_MONTSERRAT_14 1

/* 截图过渡要用（固件里对应 CONFIG_LV_USE_SNAPSHOT） */
#define LV_USE_SNAPSHOT 1
#define LV_USE_FONT_PLACEHOLDER 1

/* 性能测试版（make VARIANT=bench）不用操作系统：单线程渲染，与标定程序 calib/ 和 esp-bsp 跑分的
 * "1 个绘制单元"条件一致，测出的 CPU 耗时才能互相折算 */
#if defined(_WIN32) && !defined(AM_SIM_BENCH)
#define LV_USE_WINDOWS 1
#define LV_USE_OS LV_OS_WINDOWS /* LVGL 的 Windows 窗口驱动要求 */
#else
#define LV_USE_OS LV_OS_NONE
#endif

#endif /* LV_CONF_H */
