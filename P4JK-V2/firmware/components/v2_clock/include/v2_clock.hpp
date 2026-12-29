#pragma once
#include <cstdint>

namespace v2::clock {
void init();
void tick();                       // main task, sole writer of system time
void network(bool online);         // WiFi worker, including before teardown
void gps(int64_t utc_us);          // verified RMC, no I/O in this call
}
