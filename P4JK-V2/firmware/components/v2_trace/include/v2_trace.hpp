#pragma once
#include "v2_memory.hpp"

namespace v2::trace {
// Static identifiers only. Never pass user data, credentials, SSIDs or coordinates.
struct Tag { const char *app, *module, *name; };
struct Snapshot { int32_t ram, dma, psram; };
struct Operation {
    Tag tag;
    int64_t start;
    uint32_t id, parent;
    Snapshot before;
    uint32_t generation;
};
// Timestamped observation without heap snapshots. False while capture is disabled.
bool point(Tag tag, int64_t at, uint32_t parent, esp_err_t result, int32_t value);
Operation begin(Tag tag, uint32_t parent = 0);
void finish(Operation &op, esp_err_t result, int32_t remaining = -1);
class Scope {
public:
    explicit Scope(Tag tag, uint32_t parent = 0) : op(begin(tag, parent)) {}
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
    ~Scope() { finish(op, result); }
    uint32_t id() const { return op.id; }
    esp_err_t result = ESP_OK;
private:
    Operation op;
};
// Call after stopping producers. A failed lease stays registered for retry.
esp_err_t release_all(const char *app, Resources &owner, uint32_t parent);
// Task context only. Cursor is the last acknowledged sequence; zero starts a session.
// On success send one JSON line and advance the cursor only after durable receipt.
bool enable(bool on);
uint32_t head();
uint32_t unavailable_through();
uint64_t boot_id();
esp_err_t next(uint32_t cursor, char *out, size_t capacity, uint32_t &sequence);
}
