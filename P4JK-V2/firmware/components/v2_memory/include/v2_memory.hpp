#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"

namespace v2 {
struct Usage {
    size_t total, used, free_bytes;
    unsigned tenths; // 0..1000; a zero total means unavailable
};
struct HeapStats {
    Usage usage;
    size_t minimum, largest;
};
struct FlashStats {
    uint32_t chip_bytes;
    Usage layout; // Reserved prefix through the last partition, not bytes programmed
    Usage app;
};
struct Memory {
    HeapStats internal, internal_dma, psram;
    FlashStats flash;
};
Memory measure_memory();

// One immutable record per stage, retained for late serial readers.
enum class Stage : uint8_t { App, Lvgl, Display, Touch, Panel, WifiBefore, WifiInit, WifiOnline, Baseline, Count };
struct BootMemory {
    int64_t time_us;
    uint32_t used[3], free[3], largest[3];
};
void checkpoint(Stage stage);
bool boot_memory(Stage stage, BootMemory &out);

// Embedded in the owner, never shared with interrupt handlers. Stop producers
// before draining. A failed release retains ownership for a subsequent retry.
struct Lease {
    using Release = esp_err_t (*)(void *);
    void *handle = nullptr;
    Release release = nullptr;
    size_t bytes = 0;
    Lease *previous = nullptr;
};
class Resources {
public:
    Resources() = default;
    Resources(const Resources &) = delete;
    Resources &operator=(const Resources &) = delete;
    esp_err_t track(Lease &slot, void *handle, Lease::Release release, size_t bytes = 0);
    esp_err_t drain();
    size_t bytes() const { return bytes_; }
    size_t count() const { return count_; }
private:
    Lease *head_ = nullptr;
    size_t bytes_ = 0, count_ = 0;
};
}
