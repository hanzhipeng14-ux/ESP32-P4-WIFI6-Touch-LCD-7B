#pragma once
#include "v2_events.hpp"

namespace v2::monitor {
void watch_failures();
bool details(bool on);
void block_record(const char *device, const char *boot, char *line, size_t size);
void task_record(const char *device, const char *boot, char *line, size_t size);
void bind(Events &events);
esp_err_t start(Resources &);
void sample_status(Sample &value);
void tick();
esp_err_t stop();
}
