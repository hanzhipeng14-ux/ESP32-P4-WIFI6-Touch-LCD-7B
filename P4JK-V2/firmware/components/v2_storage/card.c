#include "card.h"
#include "sdkconfig.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "esp_vfs_fat.h"

_Static_assert(CONFIG_ESP_HOSTED_SDIO_SLOT == 1, "TF requires exclusive use of SDMMC slot 0");
static sdmmc_card_t *card;
static sd_pwr_ctrl_handle_t power;
static esp_err_t teardown;
static int prior_slots;
static bool slot_owned;

// FAT VFS ignores the return from host.deinit_p. Retain it so the UI cannot
// announce safe removal after a failed driver teardown.
static esp_err_t release_slot(int slot)
{
    sdmmc_host_state_t state = {0};
    esp_err_t err = sdmmc_host_get_state(&state);
    if (slot != SDMMC_HOST_SLOT_0 || err != ESP_OK) return teardown = ESP_ERR_INVALID_STATE;
    // IDF also calls this callback when adding the slot itself failed.
    if (!slot_owned && state.num_of_init_slots <= prior_slots) return ESP_OK;
    teardown = sdmmc_host_deinit_slot(slot);
    if (teardown == ESP_OK) slot_owned = false;
    return teardown;
}

static esp_err_t release_power(void)
{
    if (teardown == ESP_OK && power) {
        teardown = sd_pwr_ctrl_del_on_chip_ldo(power);
        if (teardown == ESP_OK) power = NULL;
    }
    return teardown;
}

bool tf_cleanup_failed(void) { return teardown != ESP_OK; }

esp_err_t tf_mount(unsigned *width, unsigned *khz)
{
    if (card || power || teardown != ESP_OK) return ESP_ERR_INVALID_STATE;
    sdmmc_host_state_t state = {0};
    esp_err_t err = sdmmc_host_get_state(&state);
    if (err != ESP_OK || state.num_of_init_slots > 1) return ESP_ERR_INVALID_STATE;
    prior_slots = state.num_of_init_slots;
    // Waveshare 7B uses the dedicated slot-0 IOMUX and on-chip LDO channel 4.
    sd_pwr_ctrl_ldo_config_t ldo = {.ldo_chan_id = 4};
    err = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &power);
    if (err != ESP_OK) return err;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.flags = SDMMC_HOST_FLAG_1BIT | SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_DEINIT_ARG;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    host.pwr_ctrl_handle = power;
    host.deinit_p = release_slot;
    const sdmmc_slot_config_t slot = {
        .cd = SDMMC_SLOT_NO_CD, .wp = SDMMC_SLOT_NO_WP, .width = 4
    };
    const esp_vfs_fat_mount_config_t fs = {
        .format_if_mount_failed = false, .max_files = 3, .disk_status_check_enable = true
    };
    err = esp_vfs_fat_sdmmc_mount(CONFIG_BSP_SD_MOUNT_POINT, &host, &slot, &fs, &card);
    if (err != ESP_OK) {
        release_power();
        return teardown == ESP_OK ? err : teardown;
    }
    slot_owned = true;
    *width = 1U << card->log_bus_width;
    *khz = card->real_freq_khz > 0 ? (unsigned)card->real_freq_khz : 0;
    return ESP_OK;
}

esp_err_t tf_capacity(uint64_t *total, uint64_t *available)
{
    if (!card) return ESP_ERR_INVALID_STATE;
    esp_err_t err = sdmmc_get_status(card);
    if (err != ESP_OK) return err;
    return esp_vfs_fat_info(CONFIG_BSP_SD_MOUNT_POINT, total, available);
}

esp_err_t tf_eject(void)
{
    if (!card) return ESP_ERR_INVALID_STATE;
    // IDF can free the card before reporting a VFS unregister error.
    esp_err_t err = esp_vfs_fat_sdcard_unmount(CONFIG_BSP_SD_MOUNT_POINT, card);
    card = NULL;
    release_power();
    if (err != ESP_OK) teardown = err;
    return teardown;
}
