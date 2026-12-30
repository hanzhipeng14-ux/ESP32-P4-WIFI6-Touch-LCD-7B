#pragma once
#include "map_core.hpp"
#include "esp_err.h"
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace v2::maps::store {
struct Key {
    uint32_t layer,z,x,y;
    unsigned slot() const { return (y%32)*32+x%32; }
    bool samePack(Key b) const { return layer==b.layer && z==b.z && x/32==b.x/32 && y/32==b.y/32; }
    bool same(Key b) const { return samePack(b) && slot()==b.slot(); }
};
inline Key key(Style s,bool label,Tile t)
{
    return {unsigned(s)*2+unsigned(label),unsigned(t.z),unsigned(t.x),unsigned(t.y)};
}
struct Item;
struct Bank;
// Metadata lives only for one base/label pass. Never retain the TF file or lease during decode.
struct Window {
    Bank *banks{};
    int current{};
    uint32_t epoch{};
    ~Window();
    Window()=default;
    Window(const Window &)=delete;
    Window &operator=(const Window &)=delete;
};
struct Stop {
    const std::atomic<int> &service;
    const std::atomic<bool> &shutdown;
    const std::atomic<bool> &touching;
    const std::atomic<bool> &cancel;
    const std::atomic<uint32_t> &activity;
    uint32_t snapshot;
    int64_t deadline;
    bool paused() const;
};
// One owner: the map coordinator. UI reads only atomic counters.
struct Store {
    Item *head{},*tail{};
    std::atomic<unsigned> used{},count{},hits{};
    std::atomic<int> state{}; // 1 reading, 2 writing, -1 unavailable, -2 bad record, -3 pressure, -4 held by another owner
    unsigned peak{};
    bool flushing{},small_batch{};
    std::atomic<bool> driving{}; // Includes short stops. Unknown speed uses idle policy.
    int64_t small_after{};
    int64_t retry_after{};
    Item *stage(Key,const uint8_t *,size_t,uint32_t);
    void accept(Item *,bool,uint32_t);
    bool lookup(Window &,Key,uint8_t *,size_t &,uint32_t);
    bool due(int64_t idle_seconds,uint32_t parent);
    void flush(const Stop &,uint32_t);
    void clear(uint32_t);
};
}
