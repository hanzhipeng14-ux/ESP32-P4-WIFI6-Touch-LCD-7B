#pragma once
#include "v2_memory.hpp"

namespace v2::files {
enum class Phase { Off, Waiting, Listening, Upload, Download, Closing, Failed };
struct View {
    Phase phase;
    unsigned revision, clients;
    uint64_t done, total, speed;
    char address[48];
    esp_err_t error;
    bool active() const { return phase!=Phase::Off && phase!=Phase::Failed; }
};
esp_err_t start(Resources &);
esp_err_t stop();
View view();
esp_err_t enable(bool on,uint32_t parent);
}
