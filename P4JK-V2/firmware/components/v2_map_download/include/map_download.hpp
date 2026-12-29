#pragma once
#include "map_core.hpp"
#include "esp_err.h"
#include <atomic>
#include <cstdint>
#include <cstddef>
namespace v2::maps {
struct Download {
    void *handle{};
    esp_err_t get(const Tile &tile,bool labels,const char *key,uint8_t *out,
                  size_t capacity,size_t &size,const std::atomic<bool> &cancel,uint32_t parent);
    void close();
    ~Download();
};
}
