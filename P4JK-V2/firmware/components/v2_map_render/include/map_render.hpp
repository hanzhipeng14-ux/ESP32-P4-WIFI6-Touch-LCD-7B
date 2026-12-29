#pragma once
#include "map_cache.hpp"
#include "lvgl.h"
namespace v2::maps {
struct View {
    lv_obj_t *page{},*info{};
    lv_image_dsc_t images[limit]{};
    int shown{};
    bool failed{};
    char line[152]{};
    bool create(lv_event_cb_t retry);
    void update(const Cache &cache);
    void destroy();
};
}
