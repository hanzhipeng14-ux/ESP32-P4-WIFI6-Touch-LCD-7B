#pragma once
#include "esp_err.h"
#include <cstdint>
namespace v2::maps {
using Key=char[33];
esp_err_t load(Key &key,uint32_t parent);
esp_err_t save(const Key &key,uint32_t parent);
// LVGL polls from its own timer. The worker never receives a page pointer.
struct ConfigRead {
    bool issued{},course{};
    // 0 = auto, 1 = day, 2 = night. A missing key reads as auto.
    uint8_t night{};
    esp_err_t direction_error{},key_status{};
    bool poll(uint32_t parent,bool check_key);
};
esp_err_t save_course(bool enabled,uint32_t parent);
// mode: 0 = auto, 1 = day, 2 = night.
esp_err_t save_night(uint8_t mode,uint32_t parent);
bool saving();
esp_err_t saved();
}
