#include "v2_theme.hpp"
#include "SensorManager.hpp"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "v2_trace.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include <atomic>
#include <cmath>
#include <ctime>

namespace v2::theme {
namespace {
// Published values. The page and the map read them from the LVGL thread; the
// worker stores a complete snapshot before clearing the busy flag.
std::atomic<uint8_t> mode_v{0}, bright_v{100}, dim_v{40};
std::atomic<bool> night_v{}, ready_v{}, busy{};
std::atomic<uint8_t> source_v{uint8_t(Source::Unset)};
std::atomic<esp_err_t> result{ESP_OK};
enum class Field { Mode, Bright, Dim };
Field field=Field::Mode;
uint8_t pending{};
struct Edit { uint8_t value; uint32_t parent; };
Edit edits[3]{};
unsigned dirty{};
int64_t retry_at{};
Setter setter{};
int applied=-1;
trace::Operation op{};
// Night lowers the panel to this share of the configured brightness. The map
// veil darkens the tiles further on top of it.
constexpr int night_share=70;
constexpr int bright_min=10, bright_max=100, dim_max=80;
// An unsynchronised clock counts as daytime.
constexpr time_t synced_from=1704067200;

const char *field_name(Field which)
{
    return which==Field::Mode ? "theme_mode_save" :
           which==Field::Bright ? "theme_bright_save" : "theme_dim_save";
}
uint8_t clamp_bright(int value)
{
    return uint8_t(value<bright_min ? bright_min : value>bright_max ? bright_max : value);
}
uint8_t clamp_dim(int value)
{
    return uint8_t(value<0 ? 0 : value>dim_max ? dim_max : value);
}
esp_err_t read_u8(nvs_handle_t h,const char *key,uint8_t &out)
{
    uint8_t value=0;
    auto err=nvs_get_u8(h,key,&value);
    if (!err) out=value;
    return err;
}
// Night decision: a forced setting wins, then the light sensor, then the clock.
bool decide(Source &why)
{
    const uint8_t mode=mode_v.load(std::memory_order_acquire);
    if (mode==1 || mode==2) { why=Source::Forced; return mode==2; }
    sensors::Snapshot light{};
    if (sensors::read(sensors::light,esp_timer_get_time()/1000,light) &&
        light.state==sensors::State::Valid && (light.valid&sensors::Lux) &&
        std::isfinite(light.values.lux) && light.values.lux<30) {
        why=Source::Light;
        return true;
    }
    const time_t now=time(nullptr);
    tm local{};
    if (now<synced_from || !localtime_r(&now,&local)) {
        why=Source::Unsynchronised;
        return false;
    }
    why=Source::Clock;
    return local.tm_hour>=18 || local.tm_hour<6;
}
void apply()
{
    if (!setter) return;
    const int percent=backlight();
    // The board support routine logs on every call, so only touch it on change.
    if (percent==applied) return;
    const auto now=esp_timer_get_time();
    if (now<retry_at) return;
    if (setter(percent)==ESP_OK) {
        applied=percent;
        retry_at=0;
    } else {
        applied=-1;
        retry_at=now+500000;
    }
}
void refresh()
{
    Source why=Source::Unset;
    night_v.store(decide(why),std::memory_order_release);
    source_v.store(uint8_t(why),std::memory_order_release);
    apply();
}
void write_field(void *)
{
    nvs_handle_t h{};
    auto err=nvs_flash_init();
    if (!err) err=nvs_open("v2_theme",NVS_READWRITE,&h);
    if (!err) {
        switch (field) {
        case Field::Mode: err=nvs_set_u8(h,"mode",pending); break;
        case Field::Bright: err=nvs_set_u8(h,"bright",pending); break;
        case Field::Dim: err=nvs_set_u8(h,"dim",pending); break;
        }
        if (!err) err=nvs_commit(h);
        nvs_close(h);
    }
    result=err;
    trace::finish(op,err);
    busy=false;
    vTaskDeleteWithCaps(nullptr);
}
void read_info(void *)
{
    nvs_handle_t h{};
    esp_err_t status=ESP_OK;
    uint8_t mode=0,bright=100,dim=40;
    bool stored=false;
    if (!esp_ptr_internal(&h)) status=ESP_ERR_INVALID_STATE;
    else {
        auto err=nvs_flash_init();
        if (!err) err=nvs_open("v2_theme",NVS_READONLY,&h);
        if (!err) {
            stored=read_u8(h,"mode",mode)==ESP_OK;
            read_u8(h,"bright",bright);
            read_u8(h,"dim",dim);
            nvs_close(h);
        } else if (err!=ESP_ERR_NVS_NOT_FOUND) status=err;
        if (!stored) {
            // One-time migration: the map used to own its own day/night switch.
            mode=0;
            nvs_handle_t legacy{};
            if (nvs_open("v2_map",NVS_READONLY,&legacy)==ESP_OK) {
                uint8_t old=0;
                if (read_u8(legacy,"night",old)==ESP_OK && old<=2) mode=old;
                nvs_close(legacy);
            }
        }
    }
    mode_v.store(mode>2 ? 0 : mode,std::memory_order_release);
    bright_v.store(clamp_bright(bright),std::memory_order_release);
    dim_v.store(clamp_dim(dim),std::memory_order_release);
    result=status;
    ready_v.store(true,std::memory_order_release);
    trace::finish(op,status);
    busy.store(false,std::memory_order_release);
    vTaskDelete(nullptr);
}
esp_err_t start_write(uint8_t value,Field which,uint32_t parent)
{
    field=which;
    pending=value;
    op=trace::begin({"system","theme",field_name(which)},parent);
    if (xTaskCreatePinnedToCoreWithCaps(write_field,"theme_write",4096,nullptr,2,nullptr,0,
            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
        trace::finish(op,ESP_ERR_NO_MEM);
        result=ESP_ERR_NO_MEM;
        busy=false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
// Single LVGL producer. Each field keeps its own last committed value,
// independent of ongoing slider previews and the in-flight worker.
esp_err_t drain()
{
    if (!dirty || busy.exchange(true)) return ESP_OK;
    unsigned i=0;
    while (!(dirty & (1u<<i))) ++i;
    dirty&=~(1u<<i);
    return start_write(edits[i].value,Field(i),edits[i].parent);
}
esp_err_t launch(uint8_t value,Field which,uint32_t parent)
{
    const auto i=unsigned(which);
    edits[i]={value,parent};
    dirty|=1u<<i;
    return drain();
}
}

void init(Setter set,uint32_t parent)
{
    setter=set;
    applied=-1;
    poll(parent);
}
bool poll(uint32_t parent)
{
    if (busy.load(std::memory_order_acquire)) {
        refresh();
        return ready_v.load(std::memory_order_acquire);
    }
    if (dirty) {
        drain();
        refresh();
        return ready_v.load(std::memory_order_acquire);
    }
    if (!ready_v.load(std::memory_order_acquire)) {
        if (!busy.exchange(true)) {
            op=trace::begin({"system","theme","theme_read"},parent);
            // IDF pvPortMallocStack uses the internal FreeRTOS heap, so idle can
            // reclaim this task without a WithCaps cleanup task.
            if (xTaskCreatePinnedToCore(read_info,"theme_read",4096,nullptr,2,nullptr,0)!=pdPASS) {
                trace::finish(op,ESP_ERR_NO_MEM);
                result=ESP_ERR_NO_MEM;
                // Keep the defaults instead of retrying a read on every poll.
                ready_v.store(true,std::memory_order_release);
                busy=false;
            }
        }
        refresh();
        return false;
    }
    refresh();
    return true;
}
bool ready() { return ready_v.load(std::memory_order_acquire); }
bool night() { return night_v.load(std::memory_order_acquire); }
Source source() { return Source(source_v.load(std::memory_order_acquire)); }
uint8_t mode() { return mode_v.load(std::memory_order_acquire); }
uint8_t bright() { return bright_v.load(std::memory_order_acquire); }
uint8_t dim() { return dim_v.load(std::memory_order_acquire); }
int backlight()
{
    const int value=bright_v.load(std::memory_order_acquire);
    return night_v.load(std::memory_order_acquire) ? value*night_share/100 : value;
}
int applied_brightness() { return applied; }
void preview_bright(int percent)
{
    bright_v=clamp_bright(percent);
    apply();
}
void preview_dim(int percent) { dim_v=clamp_dim(percent); }
esp_err_t save_mode(uint8_t value,uint32_t parent)
{
    if (value>2) return ESP_ERR_INVALID_ARG;
    mode_v.store(value,std::memory_order_release);
    refresh();
    return launch(value,Field::Mode,parent);
}
esp_err_t save_bright(uint8_t percent,uint32_t parent)
{
    const uint8_t value=clamp_bright(percent);
    bright_v.store(value,std::memory_order_release);
    refresh();
    return launch(value,Field::Bright,parent);
}
esp_err_t save_dim(uint8_t percent,uint32_t parent)
{
    const uint8_t value=clamp_dim(percent);
    dim_v.store(value,std::memory_order_release);
    refresh();
    return launch(value,Field::Dim,parent);
}
bool saving() { return dirty || busy.load(std::memory_order_acquire); }
esp_err_t saved() { return result.load(std::memory_order_acquire); }
}
