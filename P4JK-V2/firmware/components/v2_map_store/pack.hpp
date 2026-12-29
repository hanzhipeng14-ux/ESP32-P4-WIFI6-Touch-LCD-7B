#pragma once
#include "map_store.hpp"
namespace v2::maps::store {
constexpr size_t quantum=64*1024;
struct Item {
    Item *next;
    Key key;
    uint32_t size;
    bool staged;
    uint8_t *data() { return reinterpret_cast<uint8_t *>(this+1); }
    unsigned cost() const { return sizeof(Item)+size; }
};
esp_err_t read_pack(Window &,Key,uint8_t *,size_t &,uint32_t);
esp_err_t write_pack(Item *,const Stop &,uint32_t,unsigned &);
void *reserve(size_t);
}
