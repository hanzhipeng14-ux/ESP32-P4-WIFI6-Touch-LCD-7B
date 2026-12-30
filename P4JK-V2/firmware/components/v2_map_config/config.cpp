#include "map_config.hpp"
#include "nvs_flash.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "nvs.h"
#include "v2_trace.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include <atomic>
#include <cstring>
namespace v2::maps {
namespace {
std::atomic<bool> busy{};
std::atomic<esp_err_t> result{ESP_OK};
Key pending{};
// Which key the pending write targets. The API key is never mixed with the
// one-byte settings.
enum class Field { Key, Course, Night };
Field field=Field::Key;
int orientation=-1;
uint8_t night_mode{};
trace::Operation op{};
// Published by the single internal-stack worker before clearing busy.
ConfigRead snapshot{};
bool inspect_key{};
bool valid(const Key &key)
{
    return strnlen(key,sizeof(key))==32 && strspn(key,"0123456789abcdefABCDEF")==32;
}
void write_key(void *)
{
    nvs_handle_t h{};
    auto err=nvs_flash_init();
    if (!err) err=nvs_open("v2_map",NVS_READWRITE,&h);
    if (!err) {
        switch (field) {
        case Field::Key: err=nvs_set_str(h,"tdt",pending); break;
        case Field::Course: err=nvs_set_u8(h,"course",uint8_t(orientation)); break;
        case Field::Night: err=nvs_set_u8(h,"night",night_mode); break;
        }
        if (!err) err=nvs_commit(h);
        nvs_close(h);
    }
    memset(pending,0,sizeof pending);
    result=err;
    trace::finish(op,err);
    busy=false;
    vTaskDeleteWithCaps(nullptr);
}
}
static esp_err_t read_key(Key &key,uint32_t parent)
{
    trace::Scope t({"map","config","map_key_read"},parent);
    memset(key,0,sizeof key);
    nvs_handle_t h{};
    if (!esp_ptr_internal(&h)) return t.result=ESP_ERR_INVALID_STATE;
    // Flash initialization is owned by system startup or the internal-stack writer.
    auto e=nvs_open("v2_map",NVS_READONLY,&h);
    if (!e) {
        size_t size=sizeof key;
        e=nvs_get_str(h,"tdt",key,&size);
        nvs_close(h);
        if (!e && !valid(key)) e=ESP_ERR_INVALID_ARG;
    }
    t.result=e;
    return e==ESP_ERR_NVS_NOT_FOUND?ESP_ERR_NOT_FOUND:e;
}
esp_err_t load(Key &key,uint32_t parent)
{
    // Only the internal stack map_load worker needs the actual credential.
    if (busy) {
        memset(key,0,sizeof key);
        return ESP_ERR_INVALID_STATE;
    }
    return read_key(key,parent);
}
bool saving() { return busy.load(); }
esp_err_t saved() { return result.load(); }
static esp_err_t read_course(bool &course,uint32_t parent)
{
    trace::Scope t({"map","config","map_dir_read"},parent);
    nvs_handle_t h{};
    uint8_t value=0;
    if (!esp_ptr_internal(&h)) return t.result=ESP_ERR_INVALID_STATE;
    auto e=nvs_open("v2_map",NVS_READONLY,&h);
    if (!e) {
        e=nvs_get_u8(h,"course",&value);
        nvs_close(h);
    }
    if (e!=ESP_ERR_NVS_NOT_FOUND) t.result=e;
    course=!e && value==1;
    return t.result;
}
static esp_err_t read_night(uint8_t &night,uint32_t parent)
{
    trace::Scope t({"map","config","map_night_read"},parent);
    nvs_handle_t h{};
    uint8_t value=0;
    if (!esp_ptr_internal(&h)) return t.result=ESP_ERR_INVALID_STATE;
    auto e=nvs_open("v2_map",NVS_READONLY,&h);
    if (!e) {
        e=nvs_get_u8(h,"night",&value);
        nvs_close(h);
    }
    if (e!=ESP_ERR_NVS_NOT_FOUND) t.result=e;
    // An out-of-range or missing value falls back to automatic.
    night=e || value>2?0:value;
    return t.result;
}
static void read_info(void *)
{
    ConfigRead next{};
    next.direction_error=read_course(next.course,op.id);
    read_night(next.night,op.id);
    if (inspect_key) {
        Key key{};
        next.key_status=read_key(key,op.id);
        for (volatile char &ch:key) ch=0;
    }
    snapshot=next;
    auto status=next.direction_error;
    if (!status && next.key_status!=ESP_ERR_NOT_FOUND) status=next.key_status;
    trace::finish(op,status);
    busy.store(false,std::memory_order_release);
    vTaskDelete(nullptr);
}

bool ConfigRead::poll(uint32_t parent,bool check_key)
{
    // All request initiators run on LVGL. Leave/re-enter waits for any old
    // request or pending write, then starts a fresh read for this page.
    if (busy.load(std::memory_order_acquire)) return false;
    if (issued) {
        *this=snapshot;
        return true;
    }
    if (busy.exchange(true)) return false;
    inspect_key=check_key;
    op=trace::begin({"map","config","map_cfg_read"},parent);
    // IDF pvPortMallocStack uses the internal FreeRTOS heap. A dynamic task
    // can be reclaimed by idle without allocating a WithCaps cleanup task.
    if (xTaskCreatePinnedToCore(read_info,"cfg_read",4096,nullptr,2,nullptr,0)==pdPASS) {
        issued=true;
        return false;
    }
    trace::finish(op,ESP_ERR_NO_MEM);
    direction_error=key_status=ESP_ERR_NO_MEM;
    course=false;
    night=0;
    busy=false;
    return true;
}
static esp_err_t launch_write()
{
    if (xTaskCreatePinnedToCoreWithCaps(write_key,"map_key",4096,nullptr,2,nullptr,0,
            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
        memset(pending,0,sizeof pending);
        trace::finish(op,ESP_ERR_NO_MEM);
        result=ESP_ERR_NO_MEM;
        busy=false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
esp_err_t save(const Key &key,uint32_t parent)
{
    if (!valid(key)) return ESP_ERR_INVALID_ARG;
    if (busy.exchange(true)) return ESP_ERR_INVALID_STATE;
    field=Field::Key;
    orientation=-1;
    memcpy(pending,key,sizeof key);
    op=trace::begin({"map","config","map_key_save"},parent);
    return launch_write();
}
esp_err_t save_course(bool enabled,uint32_t parent)
{
    if (busy.exchange(true)) return ESP_ERR_INVALID_STATE;
    field=Field::Course;
    orientation=enabled;
    op=trace::begin({"map","config",enabled?"map_course_up":"map_north_up"},parent);
    return launch_write();
}
esp_err_t save_night(uint8_t mode,uint32_t parent)
{
    if (mode>2) return ESP_ERR_INVALID_ARG;
    if (busy.exchange(true)) return ESP_ERR_INVALID_STATE;
    field=Field::Night;
    night_mode=mode;
    op=trace::begin({"map","config",mode==1?"map_night_day":mode==2?"map_night_on":"map_night_auto"},parent);
    return launch_write();
}
}
