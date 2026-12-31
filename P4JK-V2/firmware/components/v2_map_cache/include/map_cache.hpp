#pragma once
#include "map_core.hpp"
#include "road.hpp"
#include "map_memory.hpp"
#include "map_store.hpp"
#include "esp_err.h"
#include <atomic>
#include <cstdint>
namespace v2::maps {
enum class Step { Key,Network,Clock,Loading,Base,Labels,Memory,Complete,Cancelled };
struct Slot { Tile tile; uint8_t *pixels; uint32_t parent; bool complete; unsigned changed; bool predicted; bool checked; };
struct Preview {
    static constexpr int w=512,h=278,bytes=w*h*3;
    uint8_t *pixels{};
    uint8_t *next{}; // Worker-owned until done publishes the batch.
    bool fresh{};
    std::atomic<uint32_t> build_us{};
    Camera camera{};
    std::atomic<bool> available{};
    bool tried{};
    int64_t next_save{};
};
enum class Link { Idle, Downloading, Connecting, Offline, Clock, Retry, Low, Closed };
// CPU1 owns the destination until published. LVGL alone patches late labels.
struct Mosaic {
    static constexpr int pitch=5*side*3;
    static constexpr size_t bytes=pitch*4*side;
    // Blocking hardware copy, borrowed only for this batch.
    void *client{};
    esp_err_t (*blit)(void *,const uint8_t *,uint8_t *,int,int){};
    uint8_t *dst{};
    // Previous attached sheet stays immutable until the worker publishes ready.
    const uint8_t *source{};
    int source_w{},source_h{},source_left{},source_top{};
    Camera origin{};
    struct Span { int sx{},sy{},x{},y{},w{},h{}; };
    Span overlap(const Slot *,int hits,Camera) const;
    esp_err_t (*move)(void *,const uint8_t *,uint8_t *,Span){};
    int left{},top{},width{},height{},filled{};
    std::atomic<bool> published{};
    std::atomic<uint32_t> elapsed{};
    void begin(const Slot *slots,int n);
    bool copy(const Slot &slot);
};
struct Cache {
    Mosaic mosaic;
    int hits{};
    // Single LVGL producer, single cache worker consumer. Owned by the PSRAM session.
    road::Row *records{};
    std::atomic<unsigned> pushed{}, drained{};
    uint32_t last_sample{}, lost{};
    int64_t retry_log{};
    void record(road::Row row);
    void flush_log(bool final);
    std::atomic<int> live{},https{-1}; // Link * 4 + live connections
    Preview prior;
    store::Store disk;
    std::atomic<bool> touching{};
    std::atomic<uint32_t> activity{};
    bool bypass{},rotate{};
    Style style{};
    std::atomic<int> saved{};
    std::atomic<int> active{},opening{},workers{};
    std::atomic<bool> decoding{},reading{},writing{},predicting{},waiting_labels{};
    std::atomic<uint32_t> labels_after{};
    int ahead_x{},ahead_y{};
    int look_pixels{};
    bool cruise{};
    Camera camera{};
    Memory memory;
    static constexpr int capacity=48;
    Slot slots[capacity]{};
    int retained{};
    // 0 stopped, 1 handling a batch, 2 idle with reusable HTTPS sessions.
    std::atomic<int> service{},handoff{-1};
    std::atomic<bool> shutdown{};
    Slot replacement{};
    std::atomic<int> ready{},count{};
    std::atomic<bool> cancel{},done{true};
    std::atomic<Step> step{Step::Key};
    esp_err_t result{};
    uint32_t parent{};
};
esp_err_t start(Cache &cache,Camera camera,bool force);
void clear(Cache &cache);
bool build_preview(Cache &cache);
void read_preview(Cache &cache);
esp_err_t write_preview(Cache &cache,uint8_t *scratch);
}
