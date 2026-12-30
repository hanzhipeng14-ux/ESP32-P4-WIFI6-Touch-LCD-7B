#pragma once
#include <cstdint>

namespace v2 {
// First six fields partition software image calls. Preparation and flush waits
// have separate clocks and must never be added to the inclusive frame time.
enum class MapPart : unsigned { Tile, Sheet, Scale, Rotate, Both, Prior, Pack, Capture, Ppa, Wait, Fill, Alpha, Text, Layer, OtherImage, Decor, Count };
void map_sources(const void *tiles, unsigned bytes, const void *sheet, const void *zoom, const void *prior);
void map_prepare_time(MapPart part, uint32_t elapsed);
struct DisplayStats {
    uint32_t map_us[unsigned(MapPart::Count)];
    bool map_seen;
    uint32_t elapsed_us, frames;
    int32_t syncs;
    uint32_t draw_us, flush_us, pixels, slow, bytes;
    int32_t external;
    uint32_t handlers, handler_us, touches, touch_us;
};
bool monitoring_display();
int display_hz_tenths();
void monitor_display(bool on);
void record_touch(uint32_t elapsed);
DisplayStats display_stats();
}
