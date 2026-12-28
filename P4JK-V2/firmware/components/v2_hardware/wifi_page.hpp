#pragma once
#include "lvgl.h"

namespace v2 {
void open_wifi(lv_event_t *);
void close_wifi();
bool wifi_visible();
}
