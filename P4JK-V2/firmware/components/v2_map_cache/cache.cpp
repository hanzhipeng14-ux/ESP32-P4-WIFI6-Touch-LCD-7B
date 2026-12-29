#include "map_cache.hpp"
#include "map_config.hpp"
#include "map_download.hpp"
#include "map_decode.hpp"
#include "SensorManager.hpp"
#include "v2_wifi.hpp"
#include "v2_trace.hpp"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include <ctime>
namespace v2::maps {
namespace {
constexpr size_t bytes=side*side*3;
uint8_t *allocate(size_t n)
{
    return static_cast<uint8_t *>(heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
}
bool position(double &lon,double &lat)
{
    sensors::Snapshot s{};
    constexpr auto mask=sensors::Latitude|sensors::Longitude;
    if (!sensors::read(sensors::gps,esp_timer_get_time()/1000,s) ||
        s.state!=sensors::State::Valid || (s.valid&mask)!=mask) return false;
    lon=s.values.longitude_e7/1e7;
    lat=s.values.latitude_e7/1e7;
    return lon>=-180 && lon<=180 && lat>=-90 && lat<=90;
}
esp_err_t layer(Cache &c,Slot &slot,Download &net,const Key &key,uint8_t *tmp,bool label)
{
    size_t size=0;
    {
        trace::Scope t({"map","download",label?"cva_get":"vec_get"},slot.parent);
        t.result=net.get(slot.tile,label,key,tmp,input_limit,size,c.cancel,t.id());
        if (t.result) return t.result;
    }
    Raster raster{};
    {
        trace::Scope t({"map","decode",label?"cva_png":"vec_png"},slot.parent);
        if (!unpack(tmp,size,tmp+input_limit,raster)) return t.result=ESP_ERR_INVALID_RESPONSE;
    }
    trace::Scope blend({"map","render",label?"cva_blend":"vec_bgr"},slot.parent);
    if (!composite(raster,slot.pixels,label)) return blend.result=ESP_ERR_INVALID_RESPONSE;
    return ESP_OK;
}
esp_err_t fetch(Cache &c,const Key &key,uint32_t parent)
{
    c.step=Step::Network;
    {
        trace::Scope t({"map","wifi","map_online"},parent);
        for (int i=0;!c.cancel;++i) {
            if (wifi::view(0).ip[0]) break;
            if (i>=200) return t.result=ESP_ERR_TIMEOUT;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (c.cancel) return t.result=ESP_ERR_INVALID_STATE;
    }
    c.step=Step::Clock;
    {
        trace::Scope t({"map","clock","map_time"},parent);
        for (int i=0;!c.cancel && time(nullptr)<1704067200;++i) {
            if (i>=200) return t.result=ESP_ERR_TIMEOUT;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (c.cancel) return t.result=ESP_ERR_INVALID_STATE;
    }
    double lon=0,lat=0;
    Tile tiles[limit]{};
    int count=0;
    {
        trace::Scope t({"map","gps","map_position"},parent);
        for (int i=0;i<20 && !c.cancel && !position(lon,lat);++i) vTaskDelay(pdMS_TO_TICKS(100));
        c.gps=position(lon,lat);
        if (!c.gps) { lon=116.3974; lat=39.9093; t.result=ESP_ERR_NOT_FOUND; }
    }
    {
        trace::Scope t({"map","core","map_plan"},parent);
        count=plan(lon,lat,tiles);
        if (!count) return t.result=ESP_ERR_INVALID_ARG;
        c.count=count;
    }
    if (c.cancel) return ESP_ERR_INVALID_STATE;
    c.step=Step::Loading;
    uint8_t *tmp;
    {
        trace::Scope t({"map","cache","map_scratch"},parent);
        tmp=allocate(input_limit+scratch_size);
        if (!tmp) { c.step=Step::Memory; return t.result=ESP_ERR_NO_MEM; }
    }
    Download net{};
    esp_err_t error=ESP_OK;
    bool labels=true;
    for (int i=0;i<count && !c.cancel;++i) {
        trace::Scope t({"map","cache","map_tile"},parent);
        auto &slot=c.slots[i];
        slot.tile=tiles[i];
        slot.parent=t.id();
        {
            trace::Scope alloc({"map","cache","map_pixels"},slot.parent);
            slot.pixels=allocate(bytes);
            if (!slot.pixels) { c.step=Step::Memory; error=t.result=alloc.result=ESP_ERR_NO_MEM; break; }
        }
        auto e=layer(c,slot,net,key,tmp,false);
        if (e) {
            heap_caps_free(slot.pixels);
            slot.pixels=nullptr;
            c.step=Step::Base;
            error=t.result=e;
            break;
        }
        if (labels && !c.cancel) {
            e=layer(c,slot,net,key,tmp,true);
            if (e) {
                error=t.result=e;
                labels=false; // Preserve readable base tiles when annotation service fails.
            }
        }
        c.ready=i+1;
        vTaskDelay(1);
    }
    {
        trace::Scope t({"map","cache","map_tmp_free"},parent);
        heap_caps_free(tmp);
    }
    if (c.cancel) return ESP_ERR_INVALID_STATE;
    if (c.ready==count) c.step=labels?Step::Complete:Step::Labels;
    return error;
}
esp_err_t run(Cache &c,uint32_t parent)
{
    Key key{};
    auto err=load(key,parent);
    if (err || c.cancel) return err?err:ESP_ERR_INVALID_STATE;
    wifi::Demand token{};
    c.step=Step::Network;
    {
        trace::Scope t({"map","wifi","map_acquire"},parent);
        err=t.result=wifi::acquire(token);
    }
    if (err) return err;
    err=fetch(c,key,parent);
    {
        trace::Scope t({"map","wifi","map_release"},parent);
        wifi::release(token);
    }
    return err;
}
void worker(void *arg)
{
    auto &c=*static_cast<Cache *>(arg);
    {
        trace::Scope t({"map","cache","map_load"},c.parent);
        c.result=t.result=run(c,t.id());
        if (c.cancel) {
            c.step=Step::Cancelled;
            trace::Scope stop({"map","cache","map_cancel"},t.id());
        }
    }
    c.done=true;
    vTaskDeleteWithCaps(nullptr);
}
}
esp_err_t start(Cache &c)
{
    if (xTaskCreatePinnedToCoreWithCaps(worker,"map_load",12288,&c,2,nullptr,0,
            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS) return ESP_OK;
    c.done=true;
    return ESP_ERR_NO_MEM;
}
void clear(Cache &c)
{
    for (auto &s:c.slots) { heap_caps_free(s.pixels); s={}; }
}
}
