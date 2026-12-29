#pragma once
#include <cstddef>
#include <cstdint>

namespace v2::monitor::probe {
void sample(int64_t now, const uint32_t *idle);
bool ticks_ready();
void disconnect();
void stop();
void transmit(const char *device, const char *boot, const char *image,
              char *line, size_t size, bool (*emit)(const char *));
}
