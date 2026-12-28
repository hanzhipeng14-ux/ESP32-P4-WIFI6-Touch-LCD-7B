#pragma once
#include <cstdint>

namespace v2 {
struct DisplayStats {
    uint32_t elapsed_us, frames;
    int32_t syncs;
    uint32_t draw_us, flush_us, pixels, slow, bytes;
    int32_t external;
    uint32_t handlers, handler_us, touches, touch_us;
};
void record_touch(uint32_t elapsed);
DisplayStats display_stats();
}
