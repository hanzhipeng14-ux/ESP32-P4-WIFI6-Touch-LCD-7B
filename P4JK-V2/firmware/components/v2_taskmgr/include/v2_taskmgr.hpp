#pragma once
#include "v2_memory.hpp"

namespace v2::taskmgr {
// LVGL coordinator only. The desktop owns the lifetime of this overlay.
esp_err_t home(uint32_t parent);
esp_err_t open(uint32_t parent);
esp_err_t shutdown();
esp_err_t launch(uint32_t parent);
bool foreground();
esp_err_t launch_map(uint32_t parent);
}
