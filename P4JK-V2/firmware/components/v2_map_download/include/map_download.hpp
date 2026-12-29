#pragma once
#include "map_core.hpp"
#include "esp_err.h"
#include <atomic>
#include <cstdint>
#include <cstddef>
namespace v2::maps {
struct Download {
    void *handle{};
    esp_err_t get(const Tile &tile,bool labels,Style style,const char *key,uint8_t *out,
                  size_t capacity,size_t &size,const std::atomic<bool> &cancel,const std::atomic<bool> &obsolete,std::atomic<int> &opening,uint32_t parent);
    bool alive() const;
    esp_err_t prime(uint32_t parent);
    void close();
    ~Download();
};
}
