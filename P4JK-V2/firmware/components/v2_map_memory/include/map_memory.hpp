#pragma once
#include <cstdint>
#include <cstddef>

namespace v2::maps {
// Session owned. UI changes allocations only before launch or after worker completion.
struct Memory {
    size_t held{},peak{};
    uint8_t *fast{};
    void acquire_fast(uint32_t parent);
    void release_fast(uint32_t parent);
    uint8_t *take(size_t bytes);
    void drop(uint8_t *&ptr,size_t bytes);
    bool room(size_t bytes) const;
    void report(uint32_t parent) const;
};
}
