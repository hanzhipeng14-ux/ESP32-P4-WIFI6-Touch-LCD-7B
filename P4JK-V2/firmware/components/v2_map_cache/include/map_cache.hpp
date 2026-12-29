#pragma once
#include "map_core.hpp"
#include "map_memory.hpp"
#include "esp_err.h"
#include <atomic>
#include <cstdint>
namespace v2::maps {
enum class Step { Key,Network,Clock,Loading,Base,Labels,Memory,Complete,Cancelled };
struct Slot { Tile tile; uint8_t *pixels; uint32_t parent; bool complete; unsigned changed; };
struct Cache {
    Camera camera{};
    Memory memory;
    static constexpr int capacity=48;
    Slot slots[capacity]{};
    int retained{};
    // 0 stopped, 1 handling a batch, 2 idle with reusable HTTPS sessions.
    std::atomic<int> service{},handoff{-1};
    std::atomic<bool> shutdown{};
    Slot replacement{};
    std::atomic<int> ready{},count{};
    std::atomic<bool> cancel{},done{true};
    std::atomic<Step> step{Step::Key};
    esp_err_t result{};
    uint32_t parent{};
};
esp_err_t start(Cache &cache,Camera camera,bool force);
void clear(Cache &cache);
}
