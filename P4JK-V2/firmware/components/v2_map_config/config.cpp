#include "map_config.hpp"
#include "nvs_flash.h"
#include "esp_heap_caps.h"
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
int orientation=-1;
trace::Operation op{};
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
        err=orientation<0?nvs_set_str(h,"tdt",pending):nvs_set_u8(h,"course",orientation);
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
esp_err_t load(Key &key,uint32_t parent)
{
    trace::Scope t({"map","config","map_key_read"},parent);
    memset(key,0,sizeof key);
    if (busy) return t.result=ESP_ERR_INVALID_STATE;
    nvs_handle_t h{};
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
bool saving() { return busy.load(); }
esp_err_t saved() { return result.load(); }
bool course_up(uint32_t parent)
{
    trace::Scope t({"map","config","map_dir_read"},parent);
    nvs_handle_t h{};
    uint8_t value=0;
    auto e=nvs_open("v2_map",NVS_READONLY,&h);
    if (!e) {
        e=nvs_get_u8(h,"course",&value);
        nvs_close(h);
    }
    if (e!=ESP_ERR_NVS_NOT_FOUND) t.result=e;
    return !e && value==1;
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
    orientation=-1;
    memcpy(pending,key,sizeof key);
    op=trace::begin({"map","config","map_key_save"},parent);
    return launch_write();
}
esp_err_t save_course(bool enabled,uint32_t parent)
{
    if (busy.exchange(true)) return ESP_ERR_INVALID_STATE;
    orientation=enabled;
    op=trace::begin({"map","config",enabled?"map_course_up":"map_north_up"},parent);
    return launch_write();
}
}
