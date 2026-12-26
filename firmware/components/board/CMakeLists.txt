idf_component_register(
    SRCS
        "board_backlight.c"
        "board_display.c"
        "board_sd.c"
        "lv_mem_psram.c"
        "sensirion_hal_esp.c"
    INCLUDE_DIRS
        "include"
        # 引脚定义的唯一来源：hardware/pinmap.yaml 生成的 board_pins.h
        "../../../hardware/generated"
    REQUIRES lvgl
    PRIV_REQUIRES
        esp_lcd esp_driver_i2c esp_driver_ledc esp_driver_gpio esp_driver_sdmmc sdmmc fatfs esp_hw_support
        esp_driver_ppa esp_lvgl_port esp_lcd_jd9365 esp_lcd_touch_chsc5432 sensirion fbswap esp_mm esp_timer)

# lv_mem_psram.c 里的 LVGL 内存函数只被 lvgl 库引用，而 lvgl 链接在 board 之后：先声明为未定义，链接器才会把它拉进来
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_mem_init")
