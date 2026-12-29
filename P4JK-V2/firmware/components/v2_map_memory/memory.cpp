#include "map_memory.hpp"
#include "esp_heap_caps.h"
#include "v2_trace.hpp"

namespace v2::maps {
namespace {
constexpr unsigned caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
constexpr size_t reserve=4*1024*1024;
}
bool Memory::room(size_t bytes) const
{
    return heap_caps_get_free_size(caps)>=bytes+reserve &&
           heap_caps_get_largest_free_block(caps)>=bytes;
}
uint8_t *Memory::take(size_t bytes)
{
    if (!room(bytes)) return nullptr;
    auto *p=static_cast<uint8_t *>(heap_caps_malloc(bytes,caps));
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
