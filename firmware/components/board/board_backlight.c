#include "board.h"
#include "driver/gpio.h"
#include "driver/ledc.h"

#define BL_TIMER LEDC_TIMER_0
#define BL_CHANNEL LEDC_CHANNEL_0
#define BL_RES LEDC_TIMER_10_BIT
#define BL_MAX ((1 << 10) - 1)

static bool s_ready;

esp_err_t board_backlight_init(void)
{
    /* 先用 GPIO 把 EN 拉到"灭"的电平，再交给 LEDC，避免上电到屏幕初始化完成之间闪一下白屏 */
    gpio_set_level(BOARD_PIN_LCD_BL_PWM, BOARD_LCD_BL_ACTIVE_HIGH ? 0 : 1);
    gpio_set_direction(BOARD_PIN_LCD_BL_PWM, GPIO_MODE_OUTPUT);

    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .timer_num = BL_TIMER,
        .duty_resolution = BL_RES,
        .freq_hz = BOARD_LCD_BL_PWM_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err != ESP_OK) {
        return err;
    }
    const ledc_channel_config_t ch = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BL_CHANNEL,
        .timer_sel = BL_TIMER,
        .gpio_num = BOARD_PIN_LCD_BL_PWM,
        .duty = 0,
        .flags.output_invert = BOARD_LCD_BL_ACTIVE_HIGH ? 0 : 1,
    };
    err = ledc_channel_config(&ch);
    s_ready = (err == ESP_OK);
    return err;
}

void board_backlight_set(uint8_t percent)
{
    if (!s_ready) {
        return;
    }
    if (percent > 100) {
        percent = 100;
    }
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL, (uint32_t)percent * BL_MAX / 100u);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL);
}
