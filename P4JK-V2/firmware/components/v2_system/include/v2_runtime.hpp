#pragma once
#include "v2_memory.hpp"

namespace v2 {
// Registered nodes have static lifetime. Only the coordinator mutates them.
// Dependencies must precede consumers, so teardown follows reverse order.
struct Module {
    const char *name;
    esp_err_t (*start)(Resources &);
    esp_err_t (*quiesce)();
    Resources resources{};
    Module *previous = nullptr;
    bool active = false;
    bool quiet = false;
    void (*tick)() = nullptr;
    int64_t period_us = 0;
    int64_t next_us = 0;
};

class Runtime {
public:
    esp_err_t add(Module &node, Module *requires_node = nullptr);
    esp_err_t start();
    esp_err_t stop();
    // Only short, non-blocking jobs. Return the earliest absolute deadline.
    int64_t dispatch(int64_t now_us);
private:
    Module *tail_ = nullptr;
    Module *current_ = nullptr;
    bool sealed_ = false;
};
}
