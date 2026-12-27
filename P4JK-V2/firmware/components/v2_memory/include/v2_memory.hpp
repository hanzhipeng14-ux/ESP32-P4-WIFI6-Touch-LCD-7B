#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"

namespace v2 {
struct HeapStats {
    size_t free_bytes, minimum, largest;
};
struct Memory {
    HeapStats internal, internal_dma, psram;
};
Memory measure_memory();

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
