#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "v2_memory.hpp"

namespace v2 {
struct Sample {
    uint32_t sequence;
    int64_t uptime_us;
    Memory memory;
    int64_t sample_us;
    int16_t cpu[2]; // tenths of a percent, -1 until a complete interval
    uint8_t com_mode;
};

// Single writer. Consumers copy the latest snapshot and detect skipped
// updates via sequence. Wake notifications belong to the boot coordinator.
class Events {
public:
    enum : uint32_t { SampleNow = 1, Stop = 2 };
    esp_err_t bind();
    esp_err_t request(uint32_t flags);
    uint32_t wait(TickType_t timeout);
    void publish(const Sample &value);
    Sample read();
private:
    portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    StaticEventGroup_t storage_{};
    EventGroupHandle_t signals_ = nullptr;
    Sample latest_{};
};
}
