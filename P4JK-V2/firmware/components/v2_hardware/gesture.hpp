#pragma once
#include "lvgl.h"
#include "v2_diagnostics.hpp"

namespace v2::gesture {
esp_err_t attach(lv_display_t *display, const Desktop &hooks);
void detach();
void contact(uint8_t count, bool error);
}
