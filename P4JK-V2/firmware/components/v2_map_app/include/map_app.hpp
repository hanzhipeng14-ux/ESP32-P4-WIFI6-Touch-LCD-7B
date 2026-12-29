#pragma once
#include "esp_err.h"
#include <cstdint>
namespace v2::maps {
esp_err_t launch(uint32_t parent);
esp_err_t shutdown();
bool owns(uint64_t id);
}
