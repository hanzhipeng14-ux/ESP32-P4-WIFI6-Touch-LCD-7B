#include "v2_memory.hpp"
#include "esp_heap_caps.h"

namespace v2 {
static HeapStats read_heap(uint32_t caps)
{
    multi_heap_info_t info{};
    heap_caps_get_info(&info, caps);
    return {info.total_free_bytes, info.minimum_free_bytes, info.largest_free_block};
}

Memory measure_memory()
{
    // DMA-capable internal memory overlaps the first reading.
    return {read_heap(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            read_heap(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT),
            read_heap(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)};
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
