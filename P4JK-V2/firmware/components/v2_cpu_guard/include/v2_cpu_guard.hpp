#pragma once
#include <cstdint>

namespace v2::cpu_guard {
// Main task only. The first system sample checks the timer, later samples verify it.
void check(int64_t now_us);
void stop();
}
