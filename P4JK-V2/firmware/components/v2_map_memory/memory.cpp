#include "map_memory.hpp"
#include "esp_heap_caps.h"
#include "v2_trace.hpp"

namespace v2::maps {
namespace {
constexpr unsigned caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
constexpr size_t reserve=4*1024*1024;
}
void Memory::acquire_fast(uint32_t parent)
{
    constexpr unsigned internal=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    constexpr unsigned dma=MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA;
    constexpr size_t size=96*1024;
    trace::Scope t({"map","resources","map_fast"},parent);
    if (heap_caps_get_free_size(internal)>=size+192*1024 &&
        heap_caps_get_free_size(dma)>=size+160*1024 &&
        heap_caps_get_largest_free_block(internal)>=size)
        fast=static_cast<uint8_t *>(heap_caps_malloc(size,internal));
    if (!fast) t.result=ESP_ERR_NO_MEM;
}
void Memory::release_fast(uint32_t parent)
{
    if (!fast) return;
    trace::Scope t({"map","resources","map_fast_free"},parent);
    heap_caps_free(fast);
    fast=nullptr;
}
bool Memory::room(size_t bytes) const
{
    return heap_caps_get_free_size(caps)>=bytes+reserve &&
           heap_caps_get_largest_free_block(caps)>=bytes;
}
uint8_t *Memory::take(size_t bytes)
{
    if (!room(bytes)) return nullptr;
    auto *p=static_cast<uint8_t *>(heap_caps_aligned_alloc(128,bytes,caps));
    if (p) {
        held+=bytes;
        if (held>peak) peak=held;
    }
    return p;
}
void Memory::drop(uint8_t *&ptr,size_t bytes)
{
    if (!ptr) return;
    heap_caps_free(ptr);
    ptr=nullptr;
    held-=bytes;
}
void Memory::report(uint32_t parent) const
{
    auto high=trace::begin({"map","resources","map_peak"},parent);
    trace::finish(high,ESP_OK,int(peak));
    auto left=trace::begin({"map","resources","map_left"},parent);
    trace::finish(left,held?ESP_ERR_INVALID_STATE:ESP_OK,int(held));
}
}
