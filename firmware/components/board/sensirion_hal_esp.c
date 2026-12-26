/* Sensirion 驱动的硬件抽象层（sensirion_i2c_hal.h）在 ESP-IDF 上的实现，同时负责传感器总线的初始化。
 * 这些函数只会在采集任务里被调用，所以不加锁。 */
#include "board.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sensirion_i2c_hal.h"

#define XFER_TIMEOUT_MS 20       /* 最长的一次（SPS30 读 60 字节）在 100 kHz 下约 6 ms */
#define BUS_HANG_US 15000        /* 一次传输用了这么久：总线没有上拉（模块没接）或被拉死 */
#define BUS_REST_US 250000       /* 同一轮不再等超时；总线恢复后，下一秒的采样可以重试 */
#define MAX_DEVS 8

static const char *TAG = "sensor_bus";

static i2c_master_bus_handle_t s_bus;
static struct {
    uint8_t addr;
    i2c_master_dev_handle_t dev;
} s_devs[MAX_DEVS];
static int s_dev_count;
static int64_t s_rest_until;
static int64_t s_low_log_at;
static bool s_sgp_conditioning_read;
static bool s_sgp_measurement_read;
static struct {
    uint8_t addr;
    uint16_t cmd;
    int64_t next_err[2];
    bool seen[2];
} s_trace[] = {{.addr = 0x44}, {.addr = 0x45}, {.addr = 0x46}, {.addr = 0x59}, {.addr = 0x62}, {.addr = 0x69}};

static void trace_xfer(uint8_t addr, bool read, const uint8_t *data, size_t count, esp_err_t err, int64_t t0)
{
    for (size_t i = 0; i < sizeof(s_trace) / sizeof(s_trace[0]); i++) {
        if (s_trace[i].addr != addr) {
            continue;
        }
        unsigned dir = read;
        int64_t now = esp_timer_get_time();
        if (!read) {
            s_trace[i].cmd = count >= 2 ? ((uint16_t)data[0] << 8) | data[1] : count == 1 ? data[0] : 0;
        }
        /* SCD4x 的唤醒命令不应答；不把正常的 NACK 当作故障刷屏。 */
        if (err != ESP_OK && !read && addr == 0x62 && s_trace[i].cmd == 0x36f6 &&
            now - t0 < BUS_HANG_US) {
            return;
        }
        if (err != ESP_OK && now >= s_trace[i].next_err[dir]) {
            s_trace[i].next_err[dir] = now + 5000000;
            ESP_LOGW(TAG, "0x%02x %c cmd=0x%04x %s (%lld us), SDA=%d SCL=%d",
                     addr, read ? 'R' : 'W', s_trace[i].cmd, esp_err_to_name(err),
                     (long long)(now - t0), gpio_get_level(BOARD_I2C_SENSOR_SDA),
                     gpio_get_level(BOARD_I2C_SENSOR_SCL));
        } else if (err == ESP_OK && !s_trace[i].seen[dir]) {
            s_trace[i].seen[dir] = true;
            ESP_LOGI(TAG, "0x%02x first %c OK, cmd=0x%04x", addr, read ? 'R' : 'W', s_trace[i].cmd);
        }
        if (err == ESP_OK && read && addr == 0x59) {
            bool *seen = s_trace[i].cmd == 0x2612 ? &s_sgp_conditioning_read :
                         s_trace[i].cmd == 0x2619 ? &s_sgp_measurement_read : NULL;
            if (seen && !*seen) {
                *seen = true;
                ESP_LOGI(TAG, "0x59 first sensor result read OK, cmd=0x%04x", s_trace[i].cmd);
            }
        }
        return;
    }
}

static bool lines_high(void)
{
    return gpio_get_level(BOARD_I2C_SENSOR_SDA) && gpio_get_level(BOARD_I2C_SENSOR_SCL);
}

/* 从机在读传输的半途被打断时会一直拉着 SDA，等主机把剩下的时钟走完。这里把两只脚当普通开漏 IO，
 * 手动给 9 个时钟（SDA 仍低就再补 9 个），最后发一个 STOP。控制器不能占着这两只脚。 */
static bool bus_unstick(void)
{
    const gpio_num_t sda = BOARD_I2C_SENSOR_SDA, scl = BOARD_I2C_SENSOR_SCL;
    const gpio_config_t io = {
        .pin_bit_mask = BIT64(sda) | BIT64(scl),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = BOARD_I2C_SENSOR_INTERNAL_PULLUP ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
    };
    gpio_set_level(sda, 1);
    gpio_set_level(scl, 1);
    gpio_config(&io);
    esp_rom_delay_us(10);
    for (int i = 0; i < 18 && (i < 9 || !gpio_get_level(sda)); i++) {
        gpio_set_level(scl, 0);
        esp_rom_delay_us(5);
        gpio_set_level(scl, 1);
        esp_rom_delay_us(5);
    }
    gpio_set_level(scl, 0);
    esp_rom_delay_us(5);
    gpio_set_level(sda, 0);
    esp_rom_delay_us(5);
    gpio_set_level(scl, 1);
    esp_rom_delay_us(5);
    gpio_set_level(sda, 1);
    esp_rom_delay_us(20);
    return lines_high();
}

static esp_err_t bus_create(void)
{
    const i2c_master_bus_config_t cfg = {
        .i2c_port = BOARD_I2C_SENSOR_PORT,
        .sda_io_num = BOARD_I2C_SENSOR_SDA,
        .scl_io_num = BOARD_I2C_SENSOR_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = BOARD_I2C_SENSOR_INTERNAL_PULLUP,
    };
    esp_err_t err = i2c_new_master_bus(&cfg, &s_bus);
    if (err != ESP_OK) {
        s_bus = NULL;
        ESP_LOGE(TAG, "i2c_new_master_bus: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t board_sensor_bus_init(void)
{
    /* 主控复位时传感器没有断电，可能正好停在传输半途 */
    (void)bus_unstick();
    esp_err_t err = bus_create();
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "I2C%d SDA=GPIO%d SCL=GPIO%d %d Hz, idle SDA=%d SCL=%d",
             BOARD_I2C_SENSOR_PORT, BOARD_I2C_SENSOR_SDA, BOARD_I2C_SENSOR_SCL,
             BOARD_I2C_SENSOR_FREQ_HZ, gpio_get_level(BOARD_I2C_SENSOR_SDA),
             gpio_get_level(BOARD_I2C_SENSOR_SCL));
    /* 没接的传感器每 10 秒会被探测一次，SCD41 的唤醒命令按手册本来就不应答；
     * 驱动把每一次 NACK 都记成错误日志，这里关掉，真正的故障由上层的状态和错误计数反映。 */
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    return ESP_OK;
}

bool board_sensor_bus_recover(void)
{
    const int sda = gpio_get_level(BOARD_I2C_SENSOR_SDA), scl = gpio_get_level(BOARD_I2C_SENSOR_SCL);
    /* 控制器自己的状态机也可能卡住，所以连同驱动一起拆掉重建 */
    int kept = 0;
    for (int i = 0; i < s_dev_count; i++) {
        if (i2c_master_bus_rm_device(s_devs[i].dev) != ESP_OK) {
            s_devs[kept++] = s_devs[i];
        }
    }
    s_dev_count = kept;
    if (s_bus && kept == 0 && i2c_del_master_bus(s_bus) == ESP_OK) {
        s_bus = NULL;
    }
    if (s_bus) {
        (void)i2c_master_bus_reset(s_bus); /* 拆不掉就退而求其次，用驱动自带的复位 */
    } else {
        (void)bus_unstick();
        (void)bus_create();
    }
    s_rest_until = 0;
    const bool high = s_bus && lines_high();
    ESP_LOGW(TAG, "bus recover: SDA=%d SCL=%d -> SDA=%d SCL=%d", sda, scl,
             gpio_get_level(BOARD_I2C_SENSOR_SDA), gpio_get_level(BOARD_I2C_SENSOR_SCL));
    return high;
}

static i2c_master_dev_handle_t dev_for(uint8_t addr)
{
    for (int i = 0; i < s_dev_count; i++) {
        if (s_devs[i].addr == addr) {
            return s_devs[i].dev;
        }
    }
    if (!s_bus || s_dev_count >= MAX_DEVS) {
        return NULL;
    }
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = BOARD_I2C_SENSOR_FREQ_HZ,
    };
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(s_bus, &cfg, &dev) != ESP_OK) {
        return NULL;
    }
    s_devs[s_dev_count].addr = addr;
    s_devs[s_dev_count].dev = dev;
    s_dev_count++;
    return dev;
}

/* IDF 的同步传输是忙等到超时的：传感器全没接时，一轮探测 6 次传输能占满 CPU 300 多毫秒。
 * 所以总线空闲时线不是高电平、或者上一次传输等到了超时，就让后面的传输直接失败一阵子，
 * 上层每 10 秒的重新探测因此最多只付出一次超时。 */
static i2c_master_dev_handle_t xfer_begin(uint8_t address)
{
    if (esp_timer_get_time() < s_rest_until) {
        return NULL;
    }
    int sda = gpio_get_level(BOARD_I2C_SENSOR_SDA);
    int scl = gpio_get_level(BOARD_I2C_SENSOR_SCL);
    if (!sda || !scl) {
        int64_t now = esp_timer_get_time();
        s_rest_until = now + BUS_REST_US;
        if (now >= s_low_log_at) {
            s_low_log_at = now + 5000000;
            ESP_LOGW(TAG, "before 0x%02x: bus low SDA=%d SCL=%d", address, sda, scl);
        }
        return NULL;
    }
    return dev_for(address);
}

static int8_t xfer_end(esp_err_t err, int64_t t0)
{
    if (err != ESP_OK && esp_timer_get_time() - t0 >= BUS_HANG_US) {
        s_rest_until = esp_timer_get_time() + BUS_REST_US;
    }
    return err == ESP_OK ? 0 : -1;
}

int8_t sensirion_i2c_hal_read(uint8_t address, uint8_t *data, uint8_t count)
{
    i2c_master_dev_handle_t dev = xfer_begin(address);
    if (!dev) {
        return -1;
    }
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = i2c_master_receive(dev, data, count, XFER_TIMEOUT_MS);
    int8_t result = xfer_end(err, t0);
    trace_xfer(address, true, data, count, err, t0);
    return result;
}

int8_t sensirion_i2c_hal_write(uint8_t address, const uint8_t *data, uint8_t count)
{
    i2c_master_dev_handle_t dev = xfer_begin(address);
    if (!dev) {
        return -1;
    }
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = i2c_master_transmit(dev, data, count, XFER_TIMEOUT_MS);
    int8_t result = xfer_end(err, t0);
    trace_xfer(address, false, data, count, err, t0);
    return result;
}

void sensirion_i2c_hal_sleep_usec(uint32_t useconds)
{
    /* 约定是"不少于"给定时间：不足一个节拍的部分忙等，其余让出 CPU */
    uint32_t ms = useconds / 1000u;
    if (ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(ms) + 1);
    } else {
        esp_rom_delay_us(useconds);
    }
}

void sensirion_i2c_hal_init(void)
{
}

void sensirion_i2c_hal_free(void)
{
}

int16_t sensirion_i2c_hal_select_bus(uint8_t bus_idx)
{
    return bus_idx == 0 ? 0 : -1;
}
