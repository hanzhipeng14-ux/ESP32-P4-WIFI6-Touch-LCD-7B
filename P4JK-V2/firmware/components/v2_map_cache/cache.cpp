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
constexpr size_t work=input_limit+scratch_size;
void evict(Cache &c)
{
    auto &last=c.slots[c.count.load()+--c.retained];
    c.memory.drop(last.pixels,bytes);
    last={};
}
uint8_t *allocate(Cache &c,size_t size)
{
    auto *p=c.memory.take(size);
    while (!p && c.retained) {
        evict(c);
        p=c.memory.take(size);
    }
    return p;
}
esp_err_t decode(Cache &c,Slot &slot,uint8_t *tmp,size_t size,bool label)
{
    Raster raster{};
    {
        trace::Scope t({"map","decode",label?"cva_png":"vec_png"},slot.parent);
        if (!unpack(tmp,size,tmp+input_limit,raster,c.memory.fast)) return t.result=ESP_ERR_INVALID_RESPONSE;
    }
    auto blend=trace::begin({"map","render",label?"cva_blend":"vec_bgr"},slot.parent);
    unsigned changed{};
    bool ok=composite(raster,slot.pixels,label,changed);
    trace::finish(blend,ok?ESP_OK:ESP_ERR_INVALID_RESPONSE,label && ok?int(changed):-1);
    if (!ok) return ESP_ERR_INVALID_RESPONSE;
    if (label) slot.changed=changed;
    return ESP_OK;
}

// One outstanding job. The loader owns both buffers until acknowledgement,
// even if the viewport is cancelled during decompression.
struct Decoder {
    Cache &cache;
    TaskHandle_t task{},owner{};
    Slot *slot{};
    uint8_t *tmp{};
    size_t size{};
    bool label{};
    esp_err_t result{};
    std::atomic<bool> pending{};
    explicit Decoder(Cache &c):cache(c) {}
    static void loop(void *arg)
    {
        auto &d=*static_cast<Decoder *>(arg);
        for (;;) {
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            if (!d.pending.load()) continue;
            auto target=d.owner;
            bool stop=!d.slot;
            if (!stop) {
                d.result=d.cache.cancel?ESP_ERR_INVALID_STATE:
                    decode(d.cache,*d.slot,d.tmp,d.size,d.label);
            }
            // Only local variables may be used after acknowledging shutdown.
            d.pending.store(false);
            if (stop) break;
            xTaskNotifyGive(target);
        }
        vTaskDeleteWithCaps(nullptr);
    }
    void open(uint32_t parent)
    {
        trace::Scope t({"map","decode","map_cpu1"},parent);
        owner=xTaskGetCurrentTaskHandle();
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<128*1024 ||
            xTaskCreatePinnedToCoreWithCaps(loop,"map_decode",8192,this,2,&task,1,
                    MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
            task=nullptr;
            t.result=ESP_ERR_NO_MEM;
        }
    }
    void dispatch()
    {
        pending.store(true);
        xTaskNotifyGive(task);
        do { ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(100)); } while (pending.load());
    }
    esp_err_t run(Slot &s,uint8_t *data,size_t n,bool overlay)
    {
        if (!task) return decode(cache,s,data,n,overlay);
        slot=&s;
        tmp=data;
        size=n;
        label=overlay;
        dispatch();
        return result;
    }
    void close(uint32_t parent)
    {
        if (!task) return;
        trace::Scope t({"map","decode","map_cpu1_end"},parent);
        slot=nullptr;
        pending.store(true);
        xTaskNotifyGive(task);
        while (pending.load()) vTaskDelay(1);
        task=nullptr;
    }
};
esp_err_t layer(Cache &c,Slot &slot,Download &net,const Key &key,uint8_t *tmp,bool label,Decoder &decoder)
{
    size_t size=0;
    {
        trace::Scope t({"map","download",label?"cva_get":"vec_get"},slot.parent);
        t.result=net.get(slot.tile,label,key,tmp,input_limit,size,c.cancel,t.id());
        if (t.result) return t.result;
    }
    if (c.cancel) return ESP_ERR_INVALID_STATE;
    return decoder.run(slot,tmp,size,label);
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
    const int count=c.count;
    if (c.cancel) return ESP_ERR_INVALID_STATE;
    c.step=Step::Loading;
    uint8_t *tmp;
    {
        trace::Scope t({"map","cache","map_scratch"},parent);
        tmp=allocate(c,work);
        if (!tmp) { c.step=Step::Memory; return t.result=ESP_ERR_NO_MEM; }
    }
    c.memory.acquire_fast(parent);
    Decoder decoder(c);
    decoder.open(parent);
    Download net{};
    esp_err_t error=ESP_OK;
    bool labels=true;
    for (int i=c.ready;i<count && !c.cancel;++i) {
        trace::Scope t({"map","cache","map_tile"},parent);
        auto &slot=c.slots[i];
        slot.parent=t.id();
        {
            trace::Scope alloc({"map","cache","map_pixels"},slot.parent);
            slot.pixels=allocate(c,bytes);
            if (!slot.pixels) { c.step=Step::Memory; error=t.result=alloc.result=ESP_ERR_NO_MEM; break; }
        }
        auto e=layer(c,slot,net,key,tmp,false,decoder);
        if (e) {
            c.memory.drop(slot.pixels,bytes);
            c.step=Step::Base;
            error=t.result=e;
            break;
        }
        if (!c.cancel) {
            e=layer(c,slot,net,key,tmp,true,decoder);
            if (!c.cancel && (e==ESP_ERR_TIMEOUT ||
                              (e>=0x50000+500 && e<0x50000+600))) {
                trace::Scope retry({"map","download","cva_retry"},slot.parent);
                e=retry.result=layer(c,slot,net,key,tmp,true,decoder);
            }
            if (e) {
                error=t.result=e;
                labels=false; // Preserve readable base tiles when annotation service fails.
            }
        }
        slot.complete=!e && !c.cancel;
        c.ready=i+1;
        vTaskDelay(1);
    }
    decoder.close(parent);
    {
        trace::Scope t({"map","cache","map_tmp_free"},parent);
        c.memory.drop(tmp,work);
        c.memory.release_fast(parent);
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
esp_err_t start(Cache &c,Camera camera,bool force)
{
    trace::Scope t({"map","core","map_plan"},c.parent);
    Tile tiles[limit];
    int n=plan(camera,tiles),hits=0;
    // Partition hits ahead of misses without copying pixel buffers.
    for (int i=0;i<n;++i) {
        int found=-1;
        if (!force) for (int j=hits;j<c.count.load()+c.retained;++j) {
            auto &s=c.slots[j];
            if (s.complete && s.tile.z==camera.z && s.tile.x==tiles[i].x && s.tile.y==tiles[i].y) {
                found=j;
                break;
            }
        }
        if (found<0) continue;
        auto old=c.slots[hits];
        c.slots[hits]=c.slots[found];
        c.slots[found]=old;
        c.slots[hits].tile=tiles[i];
        tiles[i]=tiles[hits++];
    }
    if (hits) { trace::Scope hit({"map","cache","map_hit"},t.id()); }
    // Compact unused tiles, preferring those from the most recent viewport.
    int keep=0;
    for (int i=hits;i<Cache::capacity;++i) {
        auto &old=c.slots[i];
        if (!old.pixels) continue;
        if (force || !old.complete || n+keep>=Cache::capacity)
            c.memory.drop(old.pixels,bytes);
        else c.slots[hits+keep++]=old;
    }
    for (int i=keep-1;i>=0;--i) c.slots[n+i]=c.slots[hits+i];
    for (int i=hits;i<Cache::capacity;++i) {
        if (i>=n && i<n+keep) continue;
        c.slots[i]={};
        if (i<n) c.slots[i].tile=tiles[i];
    }
    c.retained=keep;
    c.camera=camera;
    c.count=n;
    c.ready=hits;
    while (c.retained && !c.memory.room((n-hits)*bytes+work)) evict(c);
    c.result=ESP_OK;
    c.cancel=false;
    if (hits==n) { c.step=Step::Complete; return ESP_OK; }
    c.step=Step::Key;
    c.done=false;
    if (xTaskCreatePinnedToCoreWithCaps(worker,"map_load",12288,&c,2,nullptr,0,
            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS) return ESP_OK;
    c.step=Step::Memory;
    c.done=true;
    return t.result=c.result=ESP_ERR_NO_MEM;
}
void clear(Cache &c)
{
    for (auto &s:c.slots) { c.memory.drop(s.pixels,bytes); s={}; }
    c.retained=0;
    c.memory.report(c.parent);
}
}
