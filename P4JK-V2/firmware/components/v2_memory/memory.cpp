#include "v2_memory.hpp"
#include "esp_heap_caps.h"
#include "esp_flash.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_log.h"

namespace v2 {
static constexpr Usage usage(size_t used, size_t free_bytes)
{
    const size_t total = used + free_bytes;
    if (!total || total < used) return {};
    const auto tenths = (uint64_t{used} * 1000 + total / 2) / total;
    return {total, used, free_bytes, static_cast<unsigned>(tenths)};
}

static_assert(usage(0, 0).total == 0);
static_assert(usage(0, 1024).tenths == 0);
static_assert(usage(1835312, 4194304 - 1835312).tenths == 438);
static_assert(usage(32U << 20, 0).tenths == 1000);

static HeapStats read_heap(uint32_t caps)
{
    multi_heap_info_t info{};
    heap_caps_get_info(&info, caps);
    // Use allocated payload and free bytes from one snapshot, excluding metadata.
    return {usage(info.total_allocated_bytes, info.total_free_bytes),
            info.minimum_free_bytes, info.largest_free_block};
}

static FlashStats read_flash()
{
    FlashStats result{};
    if (esp_flash_get_physical_size(esp_flash_default_chip, &result.chip_bytes) != ESP_OK) {
        result.chip_bytes = 0;
        ESP_LOGW("memory", "Flash capacity unavailable");
    }
    size_t end = 0;
    for (auto it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
         it; it = esp_partition_next(it)) {
        const auto *entry = esp_partition_get(it);
        if (entry->flash_chip != esp_flash_default_chip) continue;
        const size_t limit = entry->address + entry->size;
        if (limit > end) end = limit;
    }
    if (end && end <= result.chip_bytes)
        result.layout = usage(end, result.chip_bytes - end);
    const auto *part = esp_ota_get_running_partition();
    if (part) {
        const esp_partition_pos_t region{part->address, part->size};
        esp_image_metadata_t meta{};
        if (esp_image_get_metadata(&region, &meta) == ESP_OK &&
            meta.image_len && meta.image_len <= part->size) {
            result.app = usage(meta.image_len, part->size - meta.image_len);
            return result;
        }
    }
    ESP_LOGW("memory", "Running application size unavailable");
    return result;
}

Memory measure_memory()
{
    static const FlashStats flash = read_flash();
    // DMA-capable internal memory overlaps the first reading.
    return {read_heap(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            read_heap(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT),
            read_heap(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), flash};
}

esp_err_t Resources::track(Lease &slot, void *handle, Lease::Release release, size_t bytes)
{
    if (!handle || !release || bytes > SIZE_MAX - bytes_) return ESP_ERR_INVALID_ARG;
    if (slot.handle) return ESP_ERR_INVALID_STATE;
    slot = {handle, release, bytes, head_};
    head_ = &slot;
    bytes_ += bytes;
    ++count_;
    return ESP_OK;
}

esp_err_t Resources::drain()
{
    while (head_) {
        Lease *slot = head_;
        const esp_err_t result = slot->release(slot->handle);
        if (result != ESP_OK) return result;
        head_ = slot->previous;
        bytes_ -= slot->bytes;
        --count_;
        *slot = {};
    }
    return ESP_OK;
}
}
