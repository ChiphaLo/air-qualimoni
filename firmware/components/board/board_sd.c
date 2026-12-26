#include "board.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdkconfig.h"
#include "sdmmc_cmd.h"

#if CONFIG_AM_SD_IO_LDO_CHAN >= 0
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#endif

static const char *TAG = "sd";

esp_err_t board_sd_mount(const char *mount_point)
{
    /* SDMMC 主机控制器由本卡槽（0 号）和 ESP-Hosted（1 号，连 C5）共用；
     * ESP-IDF 5.5 的 sdmmc_host_init() 可以重复调用，卸载也是按卡槽进行，两边互不影响。 */
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = BOARD_SDMMC_SLOT;

#if CONFIG_AM_SD_IO_LDO_CHAN >= 0
    sd_pwr_ctrl_ldo_config_t ldo_cfg = {.ldo_chan_id = CONFIG_AM_SD_IO_LDO_CHAN};
    sd_pwr_ctrl_handle_t pwr = NULL;
    esp_err_t perr = sd_pwr_ctrl_new_on_chip_ldo(&ldo_cfg, &pwr);
    if (perr != ESP_OK) {
        ESP_LOGE(TAG, "LDO %d: %s", CONFIG_AM_SD_IO_LDO_CHAN, esp_err_to_name(perr));
        return perr;
    }
    host.pwr_ctrl_handle = pwr;
#endif

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = BOARD_SDMMC_WIDTH;
    slot.clk = BOARD_PIN_SD_CLK;
    slot.cmd = BOARD_PIN_SD_CMD;
    slot.d0 = BOARD_PIN_SD_D0;
    slot.d1 = BOARD_PIN_SD_D1;
    slot.d2 = BOARD_PIN_SD_D2;
    slot.d3 = BOARD_PIN_SD_D3;
    /* 卡检测脚（BOARD_PIN_SD_DET）的有效电平要等实物到手后测量，这里先不用它，直接尝试初始化卡 */

    const esp_vfs_fat_sdmmc_mount_config_t mount = {
        .format_if_mount_failed = false, /* 不擅自格式化用户的卡 */
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };
    sdmmc_card_t *card = NULL;
    esp_err_t err = esp_vfs_fat_sdmmc_mount(mount_point, &host, &slot, &mount, &card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "未挂载存储卡: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "存储卡 %s，%llu MB", card->cid.name,
             (unsigned long long)card->csd.capacity * card->csd.sector_size / (1024 * 1024));
    return ESP_OK;
}
