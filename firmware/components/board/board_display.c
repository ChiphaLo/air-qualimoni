/* 屏幕（JD9365，MIPI-DSI 2 lane，原生 720×1280 竖屏）、触摸（CHSC5432）与 LVGL。
 * 初始化流程和时序参数沿用屏幕厂家例程 esp32p4-idf5-jd9365-mipi-lvgl-port-lvgl9，数值统一取自 board_pins.h。
 *
 * 屏幕横向安装（hardware/pinmap.yaml 的 display.mount）。显示链路：
 *   LVGL 按 1280×720 局部刷新到两块绘制缓冲（交替使用）
 *   → 每画完一块，PPA 把它逆时针旋转 BOARD_LCD_ROTATE_CCW 度，异步写进"后台"帧缓冲（CPU 同时画下一块）
 *   → 一帧画完，等 PPA 做完，把后台帧缓冲交给 DSI（只改扫描指针，下一次帧消隐生效）
 * 帧缓冲由 DSI 驱动分配 CONFIG_AM_LCD_FB_NUM 块。正在扫描和排队等待扫描的那块从不被写，所以不会撕裂；
 * 后台缓冲缺的旧改动由 fbswap 记账，开画时先用 PPA 从最新一帧补拷（components/fbswap）。
 *
 * 合成层（board_comp_*）：整屏过渡期间，界面把几张预先旋转好的纹理交给这里，每帧由 PPA 直接按块拷进后台缓冲，
 * 合成窗口内 LVGL 画的东西不旋转、不显示。一帧的开销从"CPU 画整屏 + PPA 旋转整屏"降到"PPA 拷一遍整屏"。
 * 这条链路的记账在 PC 模拟器里逐帧做过像素级比对（sim/sim_shot.c），旋转方向与 PPA 吞吐要到实物上确认。 */
#include "board.h"
#include <stdlib.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_chsc5432.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "fbswap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_host_ll.h"
#include "hal/ppa_ll.h"
#include "jd9365_init_cmds.h"
#include "sdkconfig.h"

static const char *TAG = "display";

#define FB_NUM CONFIG_AM_LCD_FB_NUM
#define DRAW_LINES CONFIG_AM_LCD_DRAW_LINES
#define DSI_BUS_ID 0

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;

static struct {
    fbs_t fbs;
    void *fb[FBS_MAX_FB];
    size_t fb_size;
    int32_t pw, ph;
    ppa_client_handle_t ppa;
    ppa_client_handle_t ppa_fill;
    ppa_srm_rotation_angle_t angle;
    SemaphoreHandle_t ppa_idle; /* PPA 队列清空时给出 */
    SemaphoreHandle_t latched;  /* 每次换页生效时给出 */
    volatile int inflight;      /* 已提交、未完成的 PPA 操作数 */
    portMUX_TYPE mux;           /* 保护 fbs.scan / fbs.queued（帧中断会改）和 inflight */
    uint32_t late_latch;        /* 等换页超时的次数（正常应为 0） */
    int64_t video_start_us;     /* 视频流开始的时间；查过 DSI 欠载后清零 */
} s = {.mux = portMUX_INITIALIZER_UNLOCKED};

/* 合成层状态：只在 LVGL 任务里读写 */
struct board_tex {
    fbs_geom_t g;   /* 横屏尺寸 + 转角 */
    int32_t pw, ph; /* 存放尺寸（面板原生方向） */
    void *buf;
    size_t size;
};

static struct {
    bool on;
    fbs_rect_t win;
    int n;
    board_tex_t *tex[FBS_COMP_MAX_LAYERS];
    fbs_comp_layer_t l[FBS_COMP_MAX_LAYERS];
    uint32_t fill_argb;
} s_comp;



static esp_err_t panel_send_short(const jd9365_lcd_init_cmd_t *cmd)
{
    /* 本板的命令表只用短包，不会等待 payload FIFO。初始化期间只有此任务往命令 FIFO 写。 */
    ESP_RETURN_ON_FALSE(cmd->data_bytes <= 1, ESP_ERR_NOT_SUPPORTED, TAG, "JD9365 short packet only");
    const TickType_t start = xTaskGetTickCount();
    while (mipi_dsi_host_ll_gen_is_cmd_fifo_full(MIPI_DSI_LL_GET_HOST(DSI_BUS_ID))) {
        ESP_RETURN_ON_FALSE(xTaskGetTickCount() - start < pdMS_TO_TICKS(100),
                            ESP_ERR_TIMEOUT, TAG, "JD9365 command FIFO timeout");
        vTaskDelay(1);
    }
    return esp_lcd_panel_io_tx_param(s_io, cmd->cmd, cmd->data, cmd->data_bytes);
}

static esp_err_t panel_send_init(void)
{
    _Static_assert(BOARD_DSI_LANES == 2 && BOARD_LCD_BITS_PER_PIXEL == 16,
                   "JD9365 initialization is for the board's 2-lane RGB565 panel");
    const gpio_config_t reset_cfg = {
        .pin_bit_mask = 1ULL << BOARD_PIN_LCD_RST,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&reset_cfg), TAG, "LCD reset GPIO");
    gpio_set_level(BOARD_PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(BOARD_PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(BOARD_PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    /* 固定面板不靠读 ID 来选驱动。IDF 5.5 的 DSI 读操作没有超时，未接屏或无应答时会卡住整个启动。 */
    const jd9365_lcd_init_cmd_t setup[] = {
        {0xE0, (const uint8_t[]){0x00}, 1, 0},           /* Page 0 */
        {LCD_CMD_MADCTL, (const uint8_t[]){0x00}, 1, 0}, /* RGB */
        {LCD_CMD_COLMOD, (const uint8_t[]){0x55}, 1, 0}, /* RGB565 */
        {0x80, (const uint8_t[]){0x01}, 1, 0},           /* 两条 DSI data lane */
    };
    for (size_t i = 0; i < sizeof(setup) / sizeof(setup[0]); ++i) {
        ESP_RETURN_ON_ERROR(panel_send_short(&setup[i]), TAG, "JD9365 setup");
    }
    for (size_t i = 0; i < lcd_init_cmds_size; ++i) {
        const jd9365_lcd_init_cmd_t *cmd = &lcd_init_cmds[i];
        ESP_RETURN_ON_ERROR(panel_send_short(cmd), TAG, "JD9365 command 0x%02x", cmd->cmd);
        if (cmd->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(cmd->delay_ms));
        }
    }
    return ESP_OK;
}

static esp_err_t panel_init(void)
{
    esp_err_t ret = ESP_OK;
    /* MIPI D-PHY 由片内 LDO 供电 */
    esp_ldo_channel_handle_t ldo = NULL;
    const esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = BOARD_DSI_PHY_LDO_CHAN,
        .voltage_mv = BOARD_DSI_PHY_LDO_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &ldo), TAG, "D-PHY LDO");

    esp_lcd_dsi_bus_handle_t dsi = NULL;
    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = DSI_BUS_ID,
        .num_data_lanes = BOARD_DSI_LANES,
        /* 让 ESP-IDF 按芯片版本选择 PLL 参考时钟；旧的 DEFAULT 别名在 P4 v3.x 上无效。 */
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = BOARD_DSI_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &dsi), fail, TAG, "DSI bus");

    const esp_lcd_dbi_io_config_t dbi_cfg = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi, &dbi_cfg, &s_io), fail, TAG, "DBI IO");
    /* ESP-IDF 的 DBI 默认要求写入 ACK；固定面板只发命令，不能因无应答堵住发送 FIFO。 */
    mipi_dsi_host_ll_enable_cmd_ack(MIPI_DSI_LL_GET_HOST(DSI_BUS_ID), false);

    const esp_lcd_dpi_panel_config_t dpi_cfg = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = BOARD_DSI_DPI_CLK_MHZ,
        .virtual_channel = 0,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs = FB_NUM,
        .video_timing = {
            .h_size = BOARD_LCD_H_RES,
            .v_size = BOARD_LCD_V_RES,
            .hsync_back_porch = BOARD_LCD_HBP,
            .hsync_pulse_width = BOARD_LCD_HSYNC,
            .hsync_front_porch = BOARD_LCD_HFP,
            .vsync_back_porch = BOARD_LCD_VBP,
            .vsync_pulse_width = BOARD_LCD_VSYNC,
            .vsync_front_porch = BOARD_LCD_VFP,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(dsi, &dpi_cfg, &s_panel), fail, TAG, "DPI panel");
    /* 供应商命令表已含 sleep out 与 display on。 */
    ESP_GOTO_ON_ERROR(panel_send_init(), fail, TAG, "JD9365");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(s_panel), fail, TAG, "panel init");
    s.video_start_us = esp_timer_get_time();
    return ESP_OK;

fail:
    if (s_panel) {
        esp_lcd_panel_del(s_panel);
        s_panel = NULL;
    }
    if (s_io) {
        esp_lcd_panel_io_del(s_io);
        s_io = NULL;
    }
    if (dsi) {
        esp_lcd_del_dsi_bus(dsi);
    }
    esp_ldo_release_channel(ldo);
    return ret;
}

/* ── 中断回调（都在 IRAM 里，只碰内部 RAM 里的变量） ── */
static IRAM_ATTR bool ppa_done_cb(ppa_client_handle_t client, ppa_event_data_t *ev, void *user)
{
    (void)client;
    (void)ev;
    (void)user;
    BaseType_t woken = pdFALSE;
    portENTER_CRITICAL_ISR(&s.mux);
    int left = --s.inflight;
    portEXIT_CRITICAL_ISR(&s.mux);
    if (left == 0) {
        xSemaphoreGiveFromISR(s.ppa_idle, &woken);
    }
    return woken == pdTRUE;
}

/* DMA 每扫完一帧就按 DSI 驱动当前的 cur_fb_index 重新开始，然后调用这里：排队的那块此刻已在扫描 */
static IRAM_ATTR bool frame_done_cb(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *ev, void *user)
{
    (void)panel;
    (void)ev;
    (void)user;
    BaseType_t woken = pdFALSE;
    bool latched = false;
    portENTER_CRITICAL_ISR(&s.mux);
    if (s.fbs.queued >= 0) { /* 与 fbs_latched() 相同，写在这里是为了留在 IRAM 里 */
        s.fbs.scan = s.fbs.queued;
        s.fbs.queued = -1;
        latched = true;
    }
    portEXIT_CRITICAL_ISR(&s.mux);
    if (latched) {
        xSemaphoreGiveFromISR(s.latched, &woken);
    }
    return woken == pdTRUE;
}

/* DSI 主机按配置的 DPI 时钟换算行时序（字节时钟），网桥按实际分出的时钟出像素。两者不一致时（例如要 63 MHz、
 * 240 MHz 只能分出 60），主机会比像素早约 2 个像素开始发一行：开机第一行欠载（INT_ST1 第 19 位 dpi_buff_pld_under），
 * 此后缓冲里一直垫着上一行末尾的 2 个像素，每行错开——横屏看就是屏幕上沿露出下沿的内容，滑动时最明显。
 * 时钟取整数分频后不再欠载；这里在开机后查一次，万一再出现就在日志里说明。 */
#define DSI_ST1_PLD_UNDER (1u << 19)

static void dsi_check_underflow(void)
{
    const uint32_t st = MIPI_DSI_LL_GET_HOST(DSI_BUS_ID)->int_st1.val; /* 读后清零 */
    if (st & DSI_ST1_PLD_UNDER) {
        ESP_LOGW(TAG, "DSI 像素缓冲欠载过（INT_ST1=%08x），画面可能按行错位，检查 DPI 时钟能否整除", (unsigned)st);
    } else {
        ESP_LOGI(TAG, "DSI 行时序正常");
    }
}

/* ── PPA ── */

static bool ppa_submit(ppa_srm_oper_config_t *op)
{
    portENTER_CRITICAL(&s.mux);
    s.inflight++;
    portEXIT_CRITICAL(&s.mux);
    esp_err_t err = ppa_do_scale_rotate_mirror(s.ppa, op);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s.mux);
        s.inflight--;
        portEXIT_CRITICAL(&s.mux);
        ESP_LOGE(TAG, "PPA: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static bool ppa_fill_submit(ppa_fill_oper_config_t *op)
{
    portENTER_CRITICAL(&s.mux);
    s.inflight++;
    portEXIT_CRITICAL(&s.mux);
    esp_err_t err = ppa_do_fill(s.ppa_fill, op);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s.mux);
        s.inflight--;
        portEXIT_CRITICAL(&s.mux);
        ESP_LOGE(TAG, "PPA fill: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static void ppa_wait_idle(void)
{
    /* 信号量可能是之前某次清空时留下的：取到后再看一眼计数 */
    int waits = 0;
    while (s.inflight > 0) {
        if (xSemaphoreTake(s.ppa_idle, pdMS_TO_TICKS(50)) != pdTRUE && ++waits == 20) {
            ESP_LOGE(TAG, "PPA 1 秒没有完成（还剩 %d 个）", s.inflight);
        }
    }
}

/* 帧缓冲之间按物理坐标拷一块（不旋转） */
static void fb_copy(int from, int to, const fbs_rect_t *logical)
{
    fbs_rect_t p;
    fbs_map_rect(&s.fbs.g, logical, &p);
    ppa_srm_oper_config_t op = {
        .in = {.buffer = s.fb[from], .pic_w = s.pw, .pic_h = s.ph, .block_w = p.x2 - p.x1 + 1,
               .block_h = p.y2 - p.y1 + 1, .block_offset_x = p.x1, .block_offset_y = p.y1,
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = s.fb[to], .buffer_size = s.fb_size, .pic_w = s.pw, .pic_h = s.ph,
                .block_offset_x = p.x1, .block_offset_y = p.y1, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    ppa_submit(&op);
}

/* ── LVGL 显示 ── */
/* PPA 旋转的硬件缺陷（ESP-IDF 里称 DIG-734）：一次操作被切成多个宏块单元、而最后一个单元小于 DMA2D 的
 * FIFO（12×128 bit，RGB565 合 96 像素）时，必须打开 bypass_mb_order，否则这次操作永远不结束，
 * 后面排队的也全部卡住，界面停在那一帧。IDF v5.5 的驱动按"不旋转"的宽高来判断，转 90°/270° 时会判断错：
 * 例如 1280×66 的块转过来最后一列单元只剩 2 像素宽，驱动却没开 bypass——主题卷帘每帧重画的条带高度
 * 常落在这种尺寸上，来回切换主题就会卡死（板上实测复现）。
 * 所以提交旋转之前，按旋转后的真实宽高和驱动的算法各判断一次，两者一致才直接交给 PPA；
 * 不一致的块切成两块，切不开的小块用 CPU 转。
 * 驱动的阈值是"小于 96 像素"，但板上实测最后一个单元正好 96 像素（例如 1024×67 转过来是 3×32）也会卡住，
 * 所以真实宽高这一侧按"不超过 96"判断。 */
#define SRM_FIFO_PX 96
#define CPU_ROT_MAX_PX 8192

static uint32_t s_srm_mb; /* SRM 宏块边长，和驱动读的是同一个寄存器 */

/* fifo_px：最后一个单元不到（或不超过）多少像素就要 bypass；驱动用 SRM_FIFO_PX，真实情况用 SRM_FIFO_PX + 1 */
static bool srm_needs_bypass(uint32_t w, uint32_t h, uint32_t mb, uint32_t fifo_px)
{
    const bool multi = w > 64 || h > mb;
    const uint32_t wl = w % 64 ? w % 64 : 64, hl = h % mb ? h % mb : mb;
    return multi && wl * hl < fifo_px;
}

static bool rot_safe(uint32_t bw, uint32_t bh)
{
    if (!s_srm_mb) {
        s_srm_mb = ppa_ll_srm_get_mb_size(PPA_LL_GET_HW) == PPA_LL_SRM_MB_SIZE_16_16 ? 16 : 32;
    }
    /* 前者：转过来以后的真实宽高；后者：驱动拿没转的宽高算 */
    return srm_needs_bypass(bh, bw, s_srm_mb, SRM_FIFO_PX + 1) == srm_needs_bypass(bw, bh, s_srm_mb, SRM_FIFO_PX);
}

static void rotate_ppa(const lv_area_t *area, uint8_t *px, uint32_t stride_px, const fbs_rect_t *r)
{
    fbs_rect_t p;
    fbs_map_rect(&s.fbs.g, r, &p);
    ppa_srm_oper_config_t op = {
        .in = {.buffer = px, .pic_w = stride_px, .pic_h = (uint32_t)lv_area_get_height(area),
               .block_w = (uint32_t)(r->x2 - r->x1 + 1), .block_h = (uint32_t)(r->y2 - r->y1 + 1),
               .block_offset_x = (uint32_t)(r->x1 - area->x1), .block_offset_y = (uint32_t)(r->y1 - area->y1),
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = s.fb[s.fbs.back], .buffer_size = s.fb_size, .pic_w = s.pw, .pic_h = s.ph,
                .block_offset_x = p.x1, .block_offset_y = p.y1, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = s.angle,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    ppa_submit(&op);
}

/* CPU 旋转一小块：先等 PPA 停下（同一缓存行里不能一边 PPA 写、一边 CPU 读改写），写完把缓存写回 PSRAM */
static void rotate_cpu(const lv_area_t *area, uint8_t *px, uint32_t stride_px, const fbs_rect_t *r)
{
    ppa_wait_idle();
    int32_t x0, y0, dxx, dxy, dyx, dyy;
    fbs_map_point(&s.fbs.g, r->x1, r->y1, &x0, &y0);
    fbs_map_point(&s.fbs.g, r->x1 + 1, r->y1, &dxx, &dxy); /* 逻辑 x 加 1 时物理坐标的变化 */
    fbs_map_point(&s.fbs.g, r->x1, r->y1 + 1, &dyx, &dyy); /* 逻辑 y 加 1 */
    dxx -= x0, dxy -= y0, dyx -= x0, dyy -= y0;
    uint16_t *fb = (uint16_t *)s.fb[s.fbs.back];
    const uint16_t *src = (const uint16_t *)px;
    for (int32_t y = r->y1; y <= r->y2; y++) {
        const uint16_t *row = src + (size_t)(y - area->y1) * stride_px + (r->x1 - area->x1);
        int32_t qx = x0 + (y - r->y1) * dyx, qy = y0 + (y - r->y1) * dyy;
        for (int32_t x = r->x1; x <= r->x2; x++, qx += dxx, qy += dxy) {
            fb[(size_t)qy * s.pw + qx] = *row++;
        }
    }
    fbs_rect_t p;
    fbs_map_rect(&s.fbs.g, r, &p);
    uint8_t *a = (uint8_t *)fb + (size_t)p.y1 * s.pw * 2;
    esp_cache_msync(a, (size_t)(p.y2 - p.y1 + 1) * s.pw * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

static void rotate_safe(const lv_area_t *area, uint8_t *px, uint32_t stride_px, const fbs_rect_t *r, int depth)
{
    const uint32_t bw = (uint32_t)(r->x2 - r->x1 + 1), bh = (uint32_t)(r->y2 - r->y1 + 1);
    if (rot_safe(bw, bh)) {
        rotate_ppa(area, px, stride_px, r);
        return;
    }
    if (bw * bh > CPU_ROT_MAX_PX && depth < 4) {
        static const uint8_t cuts[] = {32, 16, 8, 48, 24, 40, 56, 64};
        for (size_t i = 0; i < sizeof(cuts); i++) {
            const uint32_t c = cuts[i];
            if (c < bh && rot_safe(bw, c) && rot_safe(bw, bh - c)) { /* 横着切成上下两块 */
                fbs_rect_t a = {r->x1, r->y1, r->x2, r->y1 + (int32_t)c - 1}, b = {r->x1, r->y1 + (int32_t)c, r->x2, r->y2};
                rotate_ppa(area, px, stride_px, &a);
                rotate_ppa(area, px, stride_px, &b);
                return;
            }
            if (c < bw && rot_safe(c, bh) && rot_safe(bw - c, bh)) { /* 竖着切成左右两块 */
                fbs_rect_t a = {r->x1, r->y1, r->x1 + (int32_t)c - 1, r->y2}, b = {r->x1 + (int32_t)c, r->y1, r->x2, r->y2};
                rotate_ppa(area, px, stride_px, &a);
                rotate_ppa(area, px, stride_px, &b);
                return;
            }
        }
        /* 一刀切不开：沿长边对半分，再分别处理 */
        fbs_rect_t a = *r, b = *r;
        if (bh >= bw) {
            a.y2 = r->y1 + (int32_t)bh / 2 - 1;
            b.y1 = a.y2 + 1;
        } else {
            a.x2 = r->x1 + (int32_t)bw / 2 - 1;
            b.x1 = a.x2 + 1;
        }
        rotate_safe(area, px, stride_px, &a, depth + 1);
        rotate_safe(area, px, stride_px, &b, depth + 1);
        return;
    }
    rotate_cpu(area, px, stride_px, r);
}

/* 把绘制缓冲里的一块（逻辑坐标 r，落在 area 内）旋转写进后台帧缓冲 */
static void rotate_part(const lv_area_t *area, uint8_t *px, uint32_t stride_px, const fbs_rect_t *r)
{
    fbs_note_drawn(&s.fbs, r);
    rotate_safe(area, px, stride_px, r, 0);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    const lv_draw_buf_t *db = lv_display_get_buf_active(disp);
    uint32_t stride_px = db ? db->header.stride / 2 : (uint32_t)lv_area_get_width(area);
    fbs_rect_t r = {area->x1, area->y1, area->x2, area->y2};
    if (s_comp.on) { /* 合成窗口里的内容由纹理提供，LVGL 画的不要 */
        fbs_rect_t part[4];
        int n = fbs_rect_subtract(&r, &s_comp.win, part);
        for (int i = 0; i < n; i++) {
            rotate_part(area, px, stride_px, &part[i]);
        }
    } else {
        rotate_part(area, px, stride_px, &r);
    }
    /* 不在这里 flush_ready：LVGL 要复用这块绘制缓冲之前会调 flush_wait_cb */
}

static void flush_wait_cb(lv_display_t *disp)
{
    (void)disp;
    ppa_wait_idle();
}

static void frame_begin(void)
{
    int b;
    int tries = 0;
    for (;;) {
        portENTER_CRITICAL(&s.mux);
        b = fbs_pick_back(&s.fbs);
        portEXIT_CRITICAL(&s.mux);
        if (b >= 0) {
            break;
        }
        /* 两块缓冲时会走到这里：上一帧还没开始扫描，等下一次帧消隐（最多约 17 ms） */
        s.fbs.waits++;
        if (xSemaphoreTake(s.latched, pdMS_TO_TICKS(50)) != pdTRUE && ++tries >= 3) {
            /* 帧中断一直不来（不应发生）：宁可冒撕裂的风险也不能卡死界面 */
            s.late_latch++;
            ESP_LOGW(TAG, "换页超时 %u 次", (unsigned)s.late_latch);
            portENTER_CRITICAL(&s.mux);
            fbs_latched(&s.fbs);
            portEXIT_CRITICAL(&s.mux);
        }
    }
    int src = s.fbs.latest;
    static fbs_list_t copies;
    if (s_comp.on) {
        fbs_note_invalid(&s.fbs, &s_comp.win); /* 窗口整块由合成重画，不用补拷 */
    }
    fbs_begin(&s.fbs, b, &copies);
    for (int i = 0; i < copies.n; i++) {
        fb_copy(src, b, &copies.r[i]);
    }
}

/* 合成期间 LVGL 作废的区域：落在合成窗口里的部分反正不显示，就不让 LVGL 去画。
 * 完全在窗口里的缩成窗口左上角 1 个像素——仍然会出一帧（合成层要靠它刷新），但 LVGL 几乎不干活。
 * 合成结束时界面会把整个窗口重新作废。 */
static void comp_clip_invalid(lv_area_t *a)
{
    const fbs_rect_t r = {a->x1, a->y1, a->x2, a->y2};
    fbs_rect_t part[4];
    int n = fbs_rect_subtract(&r, &s_comp.win, part);
    if (n == 0) {
        *a = (lv_area_t){s_comp.win.x1, s_comp.win.y1, s_comp.win.x1, s_comp.win.y1};
    } else if (n == 1) {
        *a = (lv_area_t){part[0].x1, part[0].y1, part[0].x2, part[0].y2};
    }
}

/* 合成：按 fbs_comp_plan 的顺序把纹理拷进后台缓冲 b（先填底色，再从下层到上层） */
static void comp_draw(int b)
{
    static fbs_comp_op_t ops[FBS_COMP_MAX_OPS];
    int k = fbs_comp_plan(&s.fbs.g, &s_comp.win, s_comp.l, s_comp.n, ops, FBS_COMP_MAX_OPS);
    if (k < 0) {
        ESP_LOGW(TAG, "合成操作过多");
        k = 0;
    }
    bool filled = false;
    for (int i = 0; i < k && ops[i].layer < 0; i++) {
        const fbs_rect_t *d = &ops[i].dst;
        ppa_fill_oper_config_t f = {
            .out = {.buffer = s.fb[b], .buffer_size = s.fb_size, .pic_w = s.pw, .pic_h = s.ph,
                    .block_offset_x = d->x1, .block_offset_y = d->y1, .fill_cm = PPA_FILL_COLOR_MODE_RGB565},
            .fill_block_w = d->x2 - d->x1 + 1,
            .fill_block_h = d->y2 - d->y1 + 1,
            .fill_argb_color = {.val = s_comp.fill_argb},
            .mode = PPA_TRANS_MODE_NON_BLOCKING,
        };
        filled |= ppa_fill_submit(&f);
    }
    if (filled) {
        ppa_wait_idle(); /* 填充和拷贝在 PPA 的两个引擎上，互相不排队 */
    }
    for (int i = 0; i < k; i++) {
        if (ops[i].layer < 0) {
            continue;
        }
        const board_tex_t *t = s_comp.tex[ops[i].layer];
        const fbs_rect_t *sr = &ops[i].src, *d = &ops[i].dst;
        ppa_srm_oper_config_t op = {
            .in = {.buffer = t->buf, .pic_w = t->pw, .pic_h = t->ph, .block_w = sr->x2 - sr->x1 + 1,
                   .block_h = sr->y2 - sr->y1 + 1, .block_offset_x = sr->x1, .block_offset_y = sr->y1,
                   .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
            .out = {.buffer = s.fb[b], .buffer_size = s.fb_size, .pic_w = s.pw, .pic_h = s.ph,
                    .block_offset_x = d->x1, .block_offset_y = d->y1, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
            .scale_x = 1.0f,
            .scale_y = 1.0f,
            .mode = PPA_TRANS_MODE_NON_BLOCKING,
        };
        ppa_submit(&op);
    }
    fbs_note_drawn(&s.fbs, &s_comp.win);
}

static void frame_end(lv_display_t *disp)
{
    int b = s.fbs.back;
    if (b < 0) {
        return;
    }
    if (s_comp.on) {
        comp_draw(b);
    }
    ppa_wait_idle();
    if (s.video_start_us && esp_timer_get_time() - s.video_start_us > 300000) { /* 视频流启动阶段的欠载早已记下 */
        s.video_start_us = 0;
        dsi_check_underflow();
    }
    /* 指针落在帧缓冲内：驱动只改 cur_fb_index（并回写 1 行缓存），下一次帧消隐开始扫描这块 */
    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, s.pw, 1, s.fb[b]);
    fbs_present(&s.fbs); /* 先交面板、后记排队：帧中断夹在中间也只是多等一帧 */
    lv_display_flush_ready(disp);
}

static void disp_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_INVALIDATE_AREA) {
        lv_area_t *a = lv_event_get_param(e);
        if (s_comp.on) {
            comp_clip_invalid(a);
        }
        fbs_rect_t r = {a->x1, a->y1, a->x2, a->y2};
        fbs_note_invalid(&s.fbs, &r);
    } else if (code == LV_EVENT_RENDER_START) {
        frame_begin();
    } else if (code == LV_EVENT_REFR_READY) {
        frame_end(lv_event_get_target(e));
    }
}

static esp_err_t lvgl_display_create(lv_display_t **out)
{
    const fbs_geom_t g = {BOARD_UI_H_RES, BOARD_UI_V_RES, BOARD_LCD_ROTATE_CCW};
    fbs_init(&s.fbs, &g, FB_NUM);
    fbs_phys_size(&g, &s.pw, &s.ph);
    ESP_RETURN_ON_FALSE(s.pw == BOARD_LCD_H_RES && s.ph == BOARD_LCD_V_RES, ESP_ERR_INVALID_ARG, TAG, "界面尺寸与面板不符");
    s.angle = BOARD_LCD_ROTATE_CCW == 90    ? PPA_SRM_ROTATION_ANGLE_90
              : BOARD_LCD_ROTATE_CCW == 180 ? PPA_SRM_ROTATION_ANGLE_180
              : BOARD_LCD_ROTATE_CCW == 270 ? PPA_SRM_ROTATION_ANGLE_270
                                            : PPA_SRM_ROTATION_ANGLE_0;
    s.fb_size = (size_t)s.pw * s.ph * 2;
#if FB_NUM == 3
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(s_panel, 3, &s.fb[0], &s.fb[1], &s.fb[2]), TAG, "帧缓冲");
#else
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(s_panel, 2, &s.fb[0], &s.fb[1]), TAG, "帧缓冲");
#endif

    s.ppa_idle = xSemaphoreCreateBinary();
    s.latched = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s.ppa_idle && s.latched, ESP_ERR_NO_MEM, TAG, "信号量");
    const ppa_client_config_t ppa_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        /* 一帧开头的补拷 + 渲染中的旋转（裁掉合成窗口后一块最多拆成 4 块）+ 合成 */
        .max_pending_trans_num = FBS_MAX_RECTS + FBS_COMP_MAX_OPS + 8,
    };
    ESP_RETURN_ON_ERROR(ppa_register_client(&ppa_cfg, &s.ppa), TAG, "PPA");
    const ppa_client_config_t fill_cfg = {.oper_type = PPA_OPERATION_FILL, .max_pending_trans_num = FBS_COMP_MAX_OPS};
    ESP_RETURN_ON_ERROR(ppa_register_client(&fill_cfg, &s.ppa_fill), TAG, "PPA fill");
    const ppa_event_callbacks_t ppa_cbs = {.on_trans_done = ppa_done_cb};
    ESP_RETURN_ON_ERROR(ppa_client_register_event_callbacks(s.ppa, &ppa_cbs), TAG, "PPA 回调");
    ESP_RETURN_ON_ERROR(ppa_client_register_event_callbacks(s.ppa_fill, &ppa_cbs), TAG, "PPA 回调");
    const esp_lcd_dpi_panel_event_callbacks_t dpi_cbs = {.on_frame_buf_complete = frame_done_cb};
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(s_panel, &dpi_cbs, NULL), TAG, "帧中断");

    /* 两块绘制缓冲：CPU 画一块的同时 PPA 旋转另一块 */
    const size_t buf_bytes = (size_t)BOARD_UI_H_RES * DRAW_LINES * 2;
    void *b1 = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    void *b2 = heap_caps_aligned_alloc(128, buf_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(b1 && b2, ESP_ERR_NO_MEM, TAG, "绘制缓冲");

    lv_display_t *d = lv_display_create(BOARD_UI_H_RES, BOARD_UI_V_RES);
    ESP_RETURN_ON_FALSE(d, ESP_ERR_NO_MEM, TAG, "lv_display_create");
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, b1, b2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush_cb);
    lv_display_set_flush_wait_cb(d, flush_wait_cb);
    /* 这几个回调要先于界面里的性能记录注册：帧耗时才包含等 PPA 与换页 */
    lv_display_add_event_cb(d, disp_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(d, disp_event_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(d, disp_event_cb, LV_EVENT_REFR_READY, NULL);
    *out = d;
    ESP_LOGI(TAG, "横屏 %dx%d → 面板 %dx%d，逆时针 %d°，%d 块帧缓冲，绘制缓冲 2×%d 行", BOARD_UI_H_RES, BOARD_UI_V_RES,
             (int)s.pw, (int)s.ph, BOARD_LCD_ROTATE_CCW, FB_NUM, DRAW_LINES);
    return ESP_OK;
}

/* ── 触摸 ── */
static esp_err_t touch_init(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = BOARD_I2C_BOARD_PORT,
        .sda_io_num = BOARD_I2C_BOARD_SDA,
        .scl_io_num = BOARD_I2C_BOARD_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = BOARD_I2C_BOARD_INTERNAL_PULLUP,
    };
    i2c_master_bus_handle_t bus = NULL;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), TAG, "touch I2C bus");

    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_CHSC5432_CONFIG();
    io_cfg.dev_addr = BOARD_I2C_ADDR_CHSC5432;
    io_cfg.scl_speed_hz = BOARD_I2C_BOARD_FREQ_HZ;
    esp_lcd_panel_io_handle_t io = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io), TAG, "touch IO");

    /* 复位脚不由固件驱动（BOARD_PIN_TOUCH_RST = -1，见 pinmap.yaml 的说明）。
     * 中断脚也不交给驱动：LVGL 按固定周期轮询触摸，用不到中断，和厂家例程一致。
     * 这里的镜像/交换只用来把触摸对齐到面板原生（竖屏）坐标；横屏旋转在 touch_read_cb 里统一做。 */
    const esp_lcd_touch_config_t cfg = {
        .x_max = BOARD_TOUCH_X_MAX,
        .y_max = BOARD_TOUCH_Y_MAX,
        .rst_gpio_num = BOARD_PIN_TOUCH_RST,
        .int_gpio_num = GPIO_NUM_NC,
        .flags = {
            .swap_xy = BOARD_TOUCH_SWAP_XY,
            .mirror_x = BOARD_TOUCH_MIRROR_X,
            .mirror_y = BOARD_TOUCH_MIRROR_Y,
        },
    };
    return esp_lcd_touch_new_i2c_chsc5432(io, &cfg, &s_touch);
}

/* 触摸在自己的任务里每 8 ms 读一次（100 kHz 的 I2C 读一次约 1 ms），LVGL 只取最新结果，不在 I2C 上等。
 * 读失败时（排线接触不良等）不刷屏：连续失败后放慢到 200 ms 一次，每 10 s 汇总一条日志。 */
#define TOUCH_PERIOD_MS 8
#define TOUCH_RETRY_MS 200

static struct {
    portMUX_TYPE mux;
    int32_t x, y;
    bool pressed;
} s_tp = {.mux = portMUX_INITIALIZER_UNLOCKED};

static void touch_task(void *arg)
{
    (void)arg;
    int fails = 0;
    uint32_t errors = 0;
    int64_t last_log = 0;
    for (;;) {
        esp_lcd_touch_point_data_t pt;
        uint8_t cnt = 0;
        if (esp_lcd_touch_read_data(s_touch) == ESP_OK) {
            fails = 0;
            bool down = esp_lcd_touch_get_data(s_touch, &pt, &cnt, 1) == ESP_OK && cnt > 0;
            int32_t x = 0, y = 0;
            if (down) {
                int32_t px = pt.x < s.pw ? pt.x : s.pw - 1, py = pt.y < s.ph ? pt.y : s.ph - 1;
                fbs_unmap_point(&s.fbs.g, px, py, &x, &y);
            }
            portENTER_CRITICAL(&s_tp.mux);
            if (down) {
                s_tp.x = x;
                s_tp.y = y;
            }
            s_tp.pressed = down;
            portEXIT_CRITICAL(&s_tp.mux);
        } else {
            errors++;
            if (++fails >= 3) {
                s_tp.pressed = false;
            }
            int64_t now = esp_timer_get_time();
            if (now - last_log > 10000000) {
                last_log = now;
                ESP_LOGW(TAG, "触摸读取失败（累计 %u 次），检查触摸排线", (unsigned)errors);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(fails >= 3 ? TOUCH_RETRY_MS : TOUCH_PERIOD_MS));
    }
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    portENTER_CRITICAL(&s_tp.mux);
    data->point.x = s_tp.x;
    data->point.y = s_tp.y;
    data->state = s_tp.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    portEXIT_CRITICAL(&s_tp.mux);
}

esp_err_t board_display_init(lv_display_t **disp)
{
    ESP_RETURN_ON_ERROR(panel_init(), TAG, "屏幕初始化失败");

    /* esp_lvgl_port 只用来跑 LVGL 任务、节拍和锁；显示与触摸自己接（它的旋转不支持防撕裂） */
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 4;
    port_cfg.task_stack = 16 * 1024;
    port_cfg.task_max_sleep_ms = 500;
    port_cfg.timer_period_ms = 5;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port_cfg), TAG, "lvgl_port_init");

    ESP_RETURN_ON_FALSE(lvgl_port_lock(0), ESP_FAIL, TAG, "lvgl lock");
    lv_display_t *d = NULL;
    esp_err_t err = lvgl_display_create(&d);
    if (err == ESP_OK) {
        esp_err_t terr = touch_init();
        if (terr == ESP_OK) {
            /* 驱动里每次读失败都打两行错误；失败统计由 touch_task 汇总 */
            esp_log_level_set("CHSC5432", ESP_LOG_NONE);
            esp_log_level_set("lcd_panel.io.i2c", ESP_LOG_NONE);
            xTaskCreate(touch_task, "touch", 3072, NULL, 5, NULL);
            lv_indev_t *indev = lv_indev_create();
            lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(indev, touch_read_cb);
            lv_indev_set_display(indev, d);
        } else {
            ESP_LOGE(TAG, "触摸初始化失败（%s），屏幕仍可显示", esp_err_to_name(terr));
        }
    }
    lvgl_port_unlock();
    ESP_RETURN_ON_ERROR(err, TAG, "LVGL 显示");
    *disp = d;
    return ESP_OK;
}

bool board_lvgl_lock(uint32_t timeout_ms)
{
    return lvgl_port_lock(timeout_ms);
}

void board_lvgl_unlock(void)
{
    lvgl_port_unlock();
}

/* ── 合成层 ── */
board_tex_t *board_comp_tex_new(int32_t w, int32_t h)
{
#if CONFIG_AM_UI_COMPOSITOR
    if (!s.ppa || w <= 0 || h <= 0) {
        return NULL;
    }
    board_tex_t *t = calloc(1, sizeof(*t));
    if (!t) {
        return NULL;
    }
    t->g = (fbs_geom_t){w, h, BOARD_LCD_ROTATE_CCW};
    fbs_phys_size(&t->g, &t->pw, &t->ph);
    t->size = ((size_t)t->pw * t->ph * 2 + 127) & ~(size_t)127; /* PPA 输出要求按缓存行对齐 */
    t->buf = heap_caps_aligned_calloc(128, 1, t->size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t->buf) {
        ESP_LOGW(TAG, "纹理 %dx%d 内存不足", (int)w, (int)h);
        free(t);
        return NULL;
    }
    return t;
#else
    (void)w;
    (void)h;
    return NULL;
#endif
}

void board_comp_tex_free(board_tex_t *t)
{
    if (!t) {
        return;
    }
    for (int i = 0; i < s_comp.n; i++) {
        if (s_comp.tex[i] == t) { /* 正在用的纹理被释放：关掉合成（不应发生） */
            s_comp.on = false;
            s_comp.n = 0;
        }
    }
    ppa_wait_idle();
    heap_caps_free(t->buf);
    free(t);
}

bool board_comp_tex_grab(board_tex_t *t, int32_t x, int32_t y)
{
    const fbs_rect_t r = {x, y, x + t->g.w - 1, y + t->g.h - 1};
    if (r.x1 < 0 || r.y1 < 0 || r.x2 >= BOARD_UI_H_RES || r.y2 >= BOARD_UI_V_RES) {
        return false;
    }
    fbs_rect_t p;
    fbs_map_rect(&s.fbs.g, &r, &p);
    ppa_srm_oper_config_t op = {
        .in = {.buffer = s.fb[s.fbs.latest], .pic_w = s.pw, .pic_h = s.ph, .block_w = p.x2 - p.x1 + 1,
               .block_h = p.y2 - p.y1 + 1, .block_offset_x = p.x1, .block_offset_y = p.y1,
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = t->buf, .buffer_size = t->size, .pic_w = t->pw, .pic_h = t->ph,
                .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    bool ok = ppa_submit(&op);
    ppa_wait_idle();
    return ok;
}

bool board_comp_tex_load(board_tex_t *t, const void *px, uint32_t stride_bytes, int32_t w, int32_t h)
{
    if (w != t->g.w || h != t->g.h || !px || !rot_safe((uint32_t)w, (uint32_t)h)) {
        return false;
    }
    ppa_srm_oper_config_t op = {
        .in = {.buffer = px, .pic_w = stride_bytes / 2, .pic_h = (uint32_t)h, .block_w = (uint32_t)w,
               .block_h = (uint32_t)h, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = t->buf, .buffer_size = t->size, .pic_w = t->pw, .pic_h = t->ph,
                .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = s.angle,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    bool ok = ppa_submit(&op);
    ppa_wait_idle();
    return ok;
}

void board_comp_set(const lv_area_t *win, const board_comp_layer_t *layers, int n, lv_color_t fill)
{
    if (!win || n <= 0) {
        s_comp.on = false;
        s_comp.n = 0;
        return;
    }
    n = n > FBS_COMP_MAX_LAYERS ? FBS_COMP_MAX_LAYERS : n;
    s_comp.win = (fbs_rect_t){LV_MAX(win->x1, 0), LV_MAX(win->y1, 0), LV_MIN(win->x2, BOARD_UI_H_RES - 1),
                              LV_MIN(win->y2, BOARD_UI_V_RES - 1)};
    for (int i = 0; i < n; i++) {
        s_comp.tex[i] = layers[i].tex;
        s_comp.l[i] = (fbs_comp_layer_t){layers[i].tex->g.w, layers[i].tex->g.h, layers[i].x, layers[i].y};
    }
    s_comp.n = n;
    s_comp.fill_argb = 0xFF000000u | ((uint32_t)fill.red << 16) | ((uint32_t)fill.green << 8) | fill.blue;
    s_comp.on = s_comp.win.x1 <= s_comp.win.x2 && s_comp.win.y1 <= s_comp.win.y2;
}

#if CONFIG_AM_UI_BENCH
/* 拷贝吞吐自测：一个页面大小（面板原生 720×1168，RGB565）的错位拷贝，分别用 PPA、单核 memcpy、双核 memcpy */
#include "esp_cache.h"
#include "esp_timer.h"
#include "esp_random.h"

typedef struct {
    uint8_t *dst, *src;
    int r0, r1, shift;
    SemaphoreHandle_t done;
} cb_job_t;

static void cb_copy_rows(const cb_job_t *j)
{
    const int rowb = 720 * 2;
    for (int r = j->r0; r < j->r1; r++) {
        memcpy(j->dst + r * rowb, j->src + r * rowb + j->shift, rowb - j->shift);
        memcpy(j->dst + r * rowb + rowb - j->shift, j->src + r * rowb, j->shift);
    }
}

static void cb_task(void *arg)
{
    cb_job_t *j = arg;
    cb_copy_rows(j);
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

static bool rot_try(uint8_t *a, uint8_t *d, size_t n, int rows, uint32_t bw, uint32_t bh);

void board_copy_bench(void)
{
    const int rows = 1168, rowb = 1440;
    const size_t n = (size_t)rows * rowb;
    uint8_t *a = heap_caps_aligned_calloc(128, 1, n, MALLOC_CAP_SPIRAM);
    uint8_t *d = heap_caps_aligned_calloc(128, 1, n, MALLOC_CAP_SPIRAM);
    if (!a || !d) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        a[i] = (uint8_t)i;
    }
    esp_cache_msync(a, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    int64_t t[8];
    /* PPA */
    ppa_srm_oper_config_t op = {
        .in = {.buffer = a, .pic_w = 720, .pic_h = rows, .block_w = 720, .block_h = rows, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = d, .buffer_size = n, .pic_w = 720, .pic_h = rows, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0, .scale_x = 1.0f, .scale_y = 1.0f, .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    t[0] = esp_timer_get_time();
    ppa_submit(&op);
    ppa_wait_idle();
    t[1] = esp_timer_get_time();
    /* 单核 */
    cb_job_t j = {d, a, 0, rows, 200, NULL};
    cb_copy_rows(&j);
    t[2] = esp_timer_get_time();
    esp_cache_msync(d, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    t[3] = esp_timer_get_time();
    /* 双核 */
    cb_job_t j2 = {d, a, rows / 2, rows, 200, xSemaphoreCreateBinary()};
    j.r1 = rows / 2;
    t[4] = esp_timer_get_time();
    xTaskCreatePinnedToCore(cb_task, "cb", 3072, &j2, 20, NULL, xPortGetCoreID() ^ 1);
    cb_copy_rows(&j);
    xSemaphoreTake(j2.done, portMAX_DELAY);
    t[5] = esp_timer_get_time();
    esp_cache_msync(d, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    t[6] = esp_timer_get_time();
    /* 整块 memcpy */
    memcpy(d, a, n);
    t[7] = esp_timer_get_time();
    vSemaphoreDelete(j2.done);
    ESP_LOGI(TAG, "拷贝自测 %u KB：PPA %d us；单核 %d us + 回写 %d us；双核 %d us + 回写 %d us；整块 memcpy %d us",
             (unsigned)(n / 1024), (int)(t[1] - t[0]), (int)(t[2] - t[1]), (int)(t[3] - t[2]), (int)(t[5] - t[4]),
             (int)(t[6] - t[5]), (int)(t[7] - t[6]));

    /* 旋转尺寸自测：随机宽高，加上最后一个单元在 96 像素附近的全部尺寸；凡是 rot_safe() 放行的都应当按时完成 */
    int ok = 0, skipped = 0, edge = 0;
    bool hung = false;
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < 3000 && !hung; i++) {
        const uint32_t bw = 1 + esp_random() % 1168, bh = 1 + esp_random() % 160;
        if (!rot_safe(bw, bh)) {
            skipped++;
            continue;
        }
        hung = !rot_try(a, d, n, rows, bw, bh);
        ok += !hung;
    }
    for (uint32_t bh = 1; bh <= 160 && !hung; bh++) {
        for (uint32_t bw = 1; bw <= 1168 && !hung; bw++) {
            const uint32_t wl = bh % 64 ? bh % 64 : 64, hl = bw % s_srm_mb ? bw % s_srm_mb : s_srm_mb;
            if (wl * hl < 80 || wl * hl > 112 || !rot_safe(bw, bh)) {
                continue;
            }
            hung = !rot_try(a, d, n, rows, bw, bh);
            edge += !hung;
        }
    }
    ESP_LOGI(TAG, "旋转自测：宏块 %u，随机通过 %d 个（跳过 %d 个），96 像素附近通过 %d 个，%s，用时 %d ms", (unsigned)s_srm_mb, ok,
             skipped, edge, hung ? "有卡住" : "无卡住", (int)((esp_timer_get_time() - t0) / 1000));
    heap_caps_free(a);
    heap_caps_free(d);
}

/* 提交一次旋转并等它完成；200 ms 没完成就是卡住了（此后 PPA 不再可用） */
static bool rot_try(uint8_t *a, uint8_t *d, size_t n, int rows, uint32_t bw, uint32_t bh)
{
    ppa_srm_oper_config_t r = {
        .in = {.buffer = a, .pic_w = 1280, .pic_h = 650, .block_w = bw, .block_h = bh,
               .block_offset_x = esp_random() % (1280 - bw + 1), .block_offset_y = esp_random() % (650 - bh + 1),
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = d, .buffer_size = n, .pic_w = 720, .pic_h = rows,
                .block_offset_x = esp_random() % (720 - bh + 1), .block_offset_y = esp_random() % (rows - bw + 1),
                .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = s.angle, .scale_x = 1.0f, .scale_y = 1.0f, .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };
    if (!ppa_submit(&r)) {
        return true;
    }
    int64_t w0 = esp_timer_get_time();
    while (s.inflight > 0 && esp_timer_get_time() - w0 < 200000) {
        xSemaphoreTake(s.ppa_idle, pdMS_TO_TICKS(20));
    }
    if (s.inflight > 0) {
        ESP_LOGE(TAG, "旋转自测：%ux%u 卡住", (unsigned)bw, (unsigned)bh);
        return false;
    }
    return true;
}
#endif
