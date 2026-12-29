#pragma once
#include "map_core.hpp"
#include "esp_err.h"
#include <atomic>
#include <cstdint>
namespace v2::maps {
enum class Step { Key,Network,Clock,Loading,Base,Labels,Memory,Complete,Cancelled };
struct Slot { Tile tile; uint8_t *pixels; uint32_t parent; };
struct Cache {
    Slot slots[limit]{};
    std::atomic<int> ready{},count{};
    std::atomic<bool> cancel{},done{},gps{};
    std::atomic<Step> step{Step::Key};
    esp_err_t result{};
    uint32_t parent{};
};
esp_err_t start(Cache &cache);
void clear(Cache &cache);
}
