file(GLOB AM_UI_FONTS "src/fonts/*.c")

idf_component_register(
    SRCS
        "src/ui_bench.c"
        "src/ui_common.c"
        "src/ui_device.c"
        "src/ui_fx.c"
        "src/ui_home.c"
        "src/ui_main.c"
        "src/ui_ota.c"
        "src/ui_perf.c"
        "src/ui_settings.c"
        "src/ui_trend.c"
        ${AM_UI_FONTS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES am_core lvgl)
