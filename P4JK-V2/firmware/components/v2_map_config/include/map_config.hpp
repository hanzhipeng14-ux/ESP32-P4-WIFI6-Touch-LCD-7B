#pragma once
#include "esp_err.h"
#include <cstdint>
namespace v2::maps {
using Key=char[33];
esp_err_t load(Key &key,uint32_t parent);
esp_err_t save(const Key &key,uint32_t parent);
bool course_up(uint32_t parent);
esp_err_t save_course(bool enabled,uint32_t parent);
bool saving();
esp_err_t saved();
}
