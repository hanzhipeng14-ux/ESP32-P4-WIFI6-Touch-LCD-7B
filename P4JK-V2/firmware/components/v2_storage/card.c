#include "card.h"
#include "sdkconfig.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sd_protocol_defs.h"
#include <stdatomic.h>
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "diskio_sdmmc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>

_Static_assert(CONFIG_ESP_HOSTED_SDIO_SLOT == 1, "TF requires exclusive use of SDMMC slot 0");
// Observe only the TF host. Never call LVGL, allocate or take the storage
// lock here. Keep short transfers latched until the next status bar sample.
static atomic_uint events, readers, writers;
unsigned tf_take_activity(void)
{
    unsigned bits=atomic_exchange_explicit(&events,0,memory_order_relaxed);
    if (atomic_load_explicit(&readers,memory_order_relaxed)) bits|=TF_READ;
    if (atomic_load_explicit(&writers,memory_order_relaxed)) bits|=TF_WRITE;
    return bits;
}

static esp_err_t tf_transaction(int slot,sdmmc_command_t *cmd)
{
    unsigned bit;
    switch (cmd->opcode) {
    case MMC_READ_BLOCK_SINGLE:
    case MMC_READ_BLOCK_MULTIPLE: bit=TF_READ; break;
    case MMC_WRITE_BLOCK_SINGLE:
    case MMC_WRITE_BLOCK_MULTIPLE:
    case MMC_ERASE: bit=TF_WRITE; break;
    default: return sdmmc_host_do_transaction(slot,cmd);
    }
    atomic_uint *active=bit==TF_READ?&readers:&writers;
    atomic_fetch_add_explicit(active,1,memory_order_relaxed);
    esp_err_t result=sdmmc_host_do_transaction(slot,cmd);
    if (result!=ESP_OK || cmd->error!=ESP_OK) bit|=TF_ERROR;
    atomic_fetch_or_explicit(&events,bit,memory_order_relaxed);
    atomic_fetch_sub_explicit(active,1,memory_order_relaxed);
    return result;
}

static sdmmc_card_t *card;
static const esp_vfs_fat_mount_config_t mount_options = {
    .format_if_mount_failed = false, .max_files = 3, .disk_status_check_enable = true
};
static sd_pwr_ctrl_handle_t power;
static esp_err_t teardown;
static int prior_slots;
static bool slot_owned, detached;

// FAT VFS ignores the return from host.deinit_p. Retain it so the UI cannot
// announce safe removal after a failed driver teardown.
static esp_err_t release_slot(int slot)
{
    detached = true;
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

static esp_err_t mount_at(unsigned *width, unsigned *khz, int limit)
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
    host.do_transaction = tf_transaction;
    host.flags = SDMMC_HOST_FLAG_1BIT | SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_DEINIT_ARG;
    host.max_freq_khz = limit;
    host.pwr_ctrl_handle = power;
    host.deinit_p = release_slot;
    const sdmmc_slot_config_t slot = {
        .cd = SDMMC_SLOT_NO_CD, .wp = SDMMC_SLOT_NO_WP, .width = 4
    };
    err = esp_vfs_fat_sdmmc_mount(CONFIG_BSP_SD_MOUNT_POINT, &host, &slot, &mount_options, &card);
    if (err != ESP_OK) {
        release_power();
        return teardown == ESP_OK ? err : teardown;
    }
    detached = false;
    slot_owned = true;
    *width = 1U << card->log_bus_width;
    *khz = card->real_freq_khz > 0 ? (unsigned)card->real_freq_khz : 0;
    return ESP_OK;
}

esp_err_t tf_mount(unsigned *width, unsigned *khz)
{
    esp_err_t err = mount_at(width, khz, SDMMC_FREQ_HIGHSPEED);
    if (err == ESP_OK || teardown != ESP_OK || card || power || slot_owned ||
        err == ESP_ERR_NO_MEM || err == ESP_ERR_INVALID_STATE) return err;
    ESP_LOGW("tf", "High speed mount failed (%s), retrying at 20 MHz", esp_err_to_name(err));
    return mount_at(width, khz, SDMMC_FREQ_DEFAULT);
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

static const char *const folders[] = {"maps","tracks","themes","ota","sys","fonts","sys/cache"};

static esp_err_t drive(char *path)
{
    if (!card || detached || sdmmc_get_status(card) != ESP_OK) return ESP_ERR_INVALID_STATE;
    BYTE id = ff_diskio_get_pdrv_card(card);
    if (id >= FF_VOLUMES || id > 9) return ESP_ERR_INVALID_STATE;
    path[0] = '0' + id;
    path[1] = ':';
    path[2] = '/';
    path[3] = 0;
    return ESP_OK;
}

esp_err_t tf_format(void)
{
    char path[4];
    if (drive(path) != ESP_OK) return ESP_ERR_INVALID_STATE;
    // IDF 6.0.3 can free the card on failed remount yet return the mkfs result.
    esp_vfs_fat_mount_config_t options = mount_options;
    // IDF clamps zero to one sector. Limit FAT growth on large cards.
    if ((uint64_t)card->csd.capacity * card->csd.sector_size >= (32ULL << 30))
        options.allocation_unit_size = 32 * 1024;
    esp_err_t err = esp_vfs_fat_sdcard_format_cfg(CONFIG_BSP_SD_MOUNT_POINT, card, &options);
    if (detached) {
        card = NULL;
        release_power();
        teardown = ESP_FAIL; // VFS context is no longer safe to reuse.
        return teardown;
    }
    return err;
}

esp_err_t tf_prepare_dirs(void)
{
    char path[32];
    if (drive(path) != ESP_OK) return ESP_ERR_INVALID_STATE;
    for (size_t i=0; i<sizeof(folders)/sizeof(folders[0]); ++i) {
        strcpy(path+3, folders[i]);
        if (f_mkdir(path) != FR_OK) return ESP_FAIL;
    }
    return ESP_OK;
}

// Bounded, iterative traversal. No recursion on the worker's internal stack.
enum { LEVELS=32, PATH_BYTES=1024 };
typedef struct {
    FF_DIR dirs[LEVELS];
    size_t lengths[LEVELS];
    FILINFO file;
    char path[PATH_BYTES];
} Walk;

static esp_err_t walk(uint64_t *bytes, uint32_t *files, uint32_t *removed)
{
    Walk *w = heap_caps_calloc(1, sizeof(*w), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!w) return ESP_ERR_NO_MEM;
    esp_err_t err = drive(w->path);
    if (err != ESP_OK) { free(w); return err; }
    if (removed) strcpy(w->path+3, "sys/cache");
    FRESULT r = f_opendir(&w->dirs[0], w->path);
    if (r != FR_OK) {
        free(w);
        return removed && r == FR_NO_PATH ? ESP_OK : ESP_FAIL;
    }
    unsigned depth=1, group=6, steps=0;
    w->lengths[0] = strlen(w->path);
    const int64_t deadline = esp_timer_get_time()+30000000;
    while (depth) {
        if ((++steps % 32)==0) {
            vTaskDelay(1);
            if (esp_timer_get_time() >= deadline) { err=ESP_ERR_TIMEOUT; break; }
        }
        FF_DIR *dir = &w->dirs[depth-1];
        if (f_readdir(dir, &w->file) != FR_OK) { err=ESP_FAIL; break; }
        const char *name = w->file.fname;
        if (!*name) {
            --depth;
            if (f_closedir(dir) != FR_OK) { err=ESP_FAIL; break; }
            continue;
        }
        if (!strcmp(name,".") || !strcmp(name,"..")) continue;
        if (strpbrk(name,"/\\:") || !strcmp(name,"?")) { err=ESP_ERR_INVALID_ARG; break; }
        const bool folder = (w->file.fattrib & AM_DIR) != 0;
        const size_t n = strlen(name);
        if (removed) {
            // Only direct, ordinary temporary files. Never recurse or follow aliases.
            if (folder || (w->file.fattrib & (AM_SYS|AM_HID|AM_RDO)) ||
                n<=4 || strcasecmp(name+n-4,".tmp") || name[0]=='.') continue;
        } else {
            if (depth==1) {
                group=6;
                if (folder) for (unsigned i=0;i<6;++i)
                    if (!strcasecmp(name,folders[i])) { group=i; break; }
            }
            if (!folder) {
                bytes[group]+=w->file.fsize;
                ++files[group];
                continue;
            }
        }
        size_t pos=w->lengths[depth-1];
        if (pos+n+2>sizeof(w->path)) { err=ESP_ERR_INVALID_SIZE; break; }
        if (w->path[pos-1]!='/') w->path[pos++]='/';
        memcpy(w->path+pos,name,n+1);
        if (removed) {
            if (f_unlink(w->path)!=FR_OK) { err=ESP_FAIL; break; }
            ++*removed;
        } else {
            if (depth>=LEVELS) { err=ESP_ERR_INVALID_SIZE; break; }
            if (f_opendir(&w->dirs[depth],w->path)!=FR_OK) { err=ESP_FAIL; break; }
            w->lengths[depth++]=pos+n;
        }
    }
    while (depth) f_closedir(&w->dirs[--depth]);
    free(w);
    return err;
}

esp_err_t tf_scan(uint64_t *bytes,uint32_t *files) { return walk(bytes,files,NULL); }
esp_err_t tf_clean(uint32_t *removed) { return walk(NULL,NULL,removed); }
