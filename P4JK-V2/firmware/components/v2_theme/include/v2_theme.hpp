#pragma once
#include "esp_err.h"
#include <cstdint>

namespace v2::theme {
// Why the current day/night decision was taken.
enum class Source : uint8_t { Unset, Forced, Light, Clock, Unsynchronised };
// Applies a panel brightness percentage. Injected so this component owns no
// board support dependency and the simulator needs no stub.
using Setter = esp_err_t (*)(int percent);

// LVGL thread. Starts the asynchronous NVS read and applies the backlight.
void init(Setter setter, uint32_t parent);
// LVGL thread. Drives the NVS worker, refreshes the decision and reapplies the
// backlight only when the value changed. True once the stored values are known.
bool poll(uint32_t parent);
bool ready();
bool night();
Source source();
// 0 = auto, 1 = day, 2 = night.
uint8_t mode();
// 10..100 percent.
uint8_t bright();
// 0..80 percent of map veil opacity at night.
uint8_t dim();
// Final panel percentage for the current decision.
int backlight();
int applied_brightness();
void preview_bright(int percent);
void preview_dim(int percent);
// Each save applies immediately and persists through the shared worker.
esp_err_t save_mode(uint8_t mode, uint32_t parent);
esp_err_t save_bright(uint8_t percent, uint32_t parent);
esp_err_t save_dim(uint8_t percent, uint32_t parent);
bool saving();
esp_err_t saved();
}
