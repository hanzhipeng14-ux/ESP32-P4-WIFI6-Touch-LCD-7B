#pragma once
#include "lvgl.h"
#include "esp_err.h"

namespace v2 {
void open_wifi(lv_event_t *);
esp_err_t close_wifi(uint32_t parent = 0);
bool wifi_visible();
}
