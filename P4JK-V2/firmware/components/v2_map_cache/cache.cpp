#include "map_cache.hpp"
#include "v2_storage.hpp"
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
#include <algorithm>
#include <ctime>
#include <cmath>
#include <cstring>
#include <cstdlib>
namespace v2::maps {
void Mosaic::begin(const Slot *slots,int n)
{
    published=false;
    filled=left=top=width=height=0;
    if (!dst || !n || n>20) { dst=nullptr; return; }
    for (int i=0;i<n;i++) {
        const auto &t=slots[i].tile;
        if (t.left<left) left=t.left;
        if (t.top<top) top=t.top;
        if (t.left+side>width) width=t.left+side;
        if (t.top+side>height) height=t.top+side;
    }
    width-=left;
    height-=top;
    if (width>5*side || height>4*side || width*height!=n*side*side) dst=nullptr;
}

Mosaic::Span Mosaic::overlap(const Slot *slots,int hits,Camera camera) const
{
    if (!dst || !source || source==dst || camera.z!=origin.z || hits<2) return {};
    const double pixels=world(camera.z);
    int dx=int(std::round(camera.x*pixels)-std::round(origin.x*pixels))+left-source_left;
    dx=int(std::remainder(double(dx),pixels));
    const int dy=int(std::round(camera.y*pixels)-std::round(origin.y*pixels))+top-source_top;
    if (dx%side || dy%side) return {};
    const int x=dx<0?-dx:0,y=dy<0?-dy:0;
    const int right=width<source_w-dx?width:source_w-dx;
    const int bottom=height<source_h-dy?height:source_h-dy;
    if (right<=x || bottom<=y) return {};
    // Only reuse complete L1 hits. Predicted or missing tiles may differ.
    int matched=0;
    for (int i=0;i<hits;++i) {
        const auto &s=slots[i];
        const int u=s.tile.left-left,v=s.tile.top-top;
        if (u<x || v<y || u>=right || v>=bottom) continue;
        if (!s.complete || !s.pixels || u%side || v%side) return {};
        ++matched;
    }
    if (matched<2 || matched*side*side!=(right-x)*(bottom-y)) return {};
    return {x+dx,y+dy,x,y,right-x,bottom-y};
}

bool Mosaic::copy(const Slot &s)
{
    if (!dst || !s.pixels) return false;
    const int x=s.tile.left-left,y=s.tile.top-top;
    if (x<0 || y<0 || x+side>width || y+side>height || x%side || y%side) return false;
    auto start=esp_timer_get_time();
    bool copied=false;
    if (client && blit && !published) {
        const auto err=blit(client,s.pixels,dst,x,y);
        copied=err==ESP_OK;
        if (!copied) {
            client=nullptr;
            trace::Scope fail({"map","render","map_ppa_fail"},s.parent);
            fail.result=err;
        }
    }
    if (!copied) for (int row=0;row<side;++row)
        memcpy(dst+(row+y)*pitch+x*3,s.pixels+row*side*3,side*3);
    elapsed.fetch_add(uint32_t(esp_timer_get_time()-start));
    return true;
}

namespace {
void stage_base(Cache &c,const Slot &slot,bool resident=false)
{
    auto &m=c.mosaic;
    if (!m.dst || c.cancel || c.shutdown) return;
    trace::Scope copy({"map","render","map_pack"},slot.parent);
    if (!resident && !m.copy(slot)) { copy.result=ESP_ERR_INVALID_SIZE; return; }
    if (++m.filled==c.count) m.published=true;
}

constexpr size_t bytes=side*side*3;
constexpr size_t work=input_limit+scratch_size;
static_assert(Preview::bytes<=work);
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
    if (!p && c.disk.head) {
        // Only the coordinator calls allocate(). Never sacrifice visible tiles for pending writes.
        c.disk.clear(c.parent);
        p=c.memory.take(size);
    }
    return p;
}
esp_err_t decode(Cache &c,Slot &slot,uint8_t *tmp,size_t size,bool label)
{
    struct Busy {
        Cache &c;
        ~Busy() { c.decoding=false; }
    } busy{c};
    c.decoding=true;
    if (!label && size>=2 && tmp[0]==0xff && tmp[1]==0xd8) {
        trace::Scope t({"map","decode","map_jpeg"},slot.parent);
        return t.result=jpeg_tile(tmp,size,slot.pixels);
    }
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
                d.result=d.cache.shutdown?ESP_ERR_INVALID_STATE:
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
void publish(Cache &c,Link state,int live=0)
{
    int code=int(state)*4+live;
    if (c.https.exchange(code)==code) return;
    auto op=trace::begin({"map","https","net_pool"},c.parent);
    trace::finish(op,ESP_OK,code);
}

struct Pool {
    Download spare;
    std::atomic<int> pending{}; // 0 free, 1 handshake, 2 joined by coordinator next tick
    uint32_t owner{};
    int64_t next{},up{};
    unsigned delay=2;
    bool stale{};
    std::atomic<bool> attempted{};
    static void warm(void *arg)
    {
        auto &p=*static_cast<Pool *>(arg);
        {
            trace::Scope op({"map","https",p.attempted?"net_reprime":"net_prime"},p.owner);
            p.attempted=true;
            op.result=p.spare.prime(op.id());
        }
        p.pending=2;
        vTaskDeleteWithCaps(nullptr);
    }
    void backoff()
    {
        next=esp_timer_get_time()+delay*1000000LL;
        delay=delay>=30?60:delay*2;
    }
    int inspect(Cache &c)
    {
        int n=0;
        for (auto &client:clients) if (client.handle) {
            if (!client.alive()) {
                trace::Scope dead({"map","https","net_idle_fin"},c.parent);
                client.close();
            } else {
                if (&clients[n]!=&client) {
                    clients[n].handle=client.handle;
                    client.handle=nullptr;
                }
                ++n;
            }
        }
        return n;
    }
    void maintain(Cache &c)
    {
        const auto now=esp_timer_get_time();
        const bool low=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<96*1024;
        if (c.shutdown || low || (acquired && ip[0] && !online())) {
            if (pending) stale=true;
            trim(0,c.parent,c.shutdown?"net_trim_exit":low?"net_trim_limit":"net_trim_link");
            ip[0]=0;
            if (low) next=now+5000000;
        }
        int n=inspect(c);
        if (pending==2) {
            if (!stale && !n && spare.alive()) {
                clients[0].handle=spare.handle;
                spare.handle=nullptr;
                ++n;
            } else {
                if (!stale && !n) backoff();
                spare.close();
            }
            pending=0;
            stale=false;
        }
        if (!n && up) {
            auto span=trace::begin({"map","https","net_available"},c.parent);
            trace::finish(span,ESP_OK,int((now-up)/1000000));
            if (now-up<10000000) backoff();
            up=0;
        }
        if (c.shutdown) {
            if (!pending && !acquired && !n) publish(c,Link::Closed);
            return;
        }
        if (low) return publish(c,Link::Low);
        if (n) {
            attempted=true;
            if (!up) up=now;
            if (now-up>=30000000) delay=2;
            return publish(c,Link::Idle,n);
        }
        if (pending) return publish(c,Link::Connecting);
        if (now<next) return publish(c,Link::Retry);
        if (!acquired) {
            trace::Scope op({"map","wifi","map_acquire"},c.parent);
            op.result=wifi::acquire(token);
            if (op.result) { backoff(); return publish(c,Link::Offline); }
            acquired=true;
        }
        auto r=wifi::view(0);
        if (!r.ip[0]) return publish(c,Link::Offline);
        if (time(nullptr)<1704067200) return publish(c,Link::Clock);
        if (c.service!=2 || c.shutdown) return;
        memcpy(ip,r.ip,sizeof ip);
        memcpy(ssid,r.connected,sizeof ssid);
        owner=c.parent;
        pending=1;
        if (xTaskCreatePinnedToCoreWithCaps(warm,"tdt_prime",12288,this,1,nullptr,tskNO_AFFINITY,
                MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
            pending=0;
            trace::Scope fail({"map","https","net_prime"},c.parent);
            fail.result=ESP_ERR_NO_MEM;
            backoff();
            return publish(c,Link::Low);
        }
        publish(c,Link::Connecting);
    }
    Download clients[3];
    wifi::Demand token{wifi::Demand::Mode::map};
    bool acquired{};
    char ip[16]{},ssid[33]{};
    void trim(int keep,uint32_t parent,const char *reason)
    {
        for (int i=keep;i<3;++i) if (clients[i].handle) {
            trace::Scope cause({"map","https",reason},parent);
            trace::Scope close({"map","https","net_close"},cause.id());
            clients[i].close();
        }
        if (!keep && pending) stale=true;
        if (!keep && acquired) {
            trace::Scope t({"map","wifi","map_release"},parent);
            wifi::release(token);
            acquired=false;
            ip[0]=ssid[0]=0;
        }
    }
    bool online() const
    {
        auto r=wifi::view(0);
        return r.ip[0] && !strcmp(r.ip,ip) && !strcmp(r.connected,ssid);
    }
};

// Each lane owns one client and one response buffer. Only the coordinator
// allocates pixels and sends jobs to the single CPU1 decoder.
struct Lane {
    Download *net{};
    Cache *cache{};
    const char *key{};
    uint8_t *tmp{};
    TaskHandle_t task{};
    std::atomic<int> state{}; // idle, request, response, stop, stopped
    Tile tile{};
    int index{},number{};
    bool label{};
    size_t size{};
    uint32_t parent{};
    esp_err_t result{};
    void request()
    {
        auto lane=trace::begin({"map","download",number==0?"net_lane1":number==1?"net_lane2":"net_lane3"},parent);
        auto get=[&]() {
            trace::Scope t({"map","download",label?"cva_get":"vec_get"},lane.id);
            ++cache->active;
            auto err=net->get(tile,label,cache->style,key,tmp,input_limit,size,cache->shutdown,cache->cancel,cache->opening,t.id());
            --cache->active;
            t.result=err;
            return err;
        };
        {
            trace::Scope cpu({"map","download",xPortGetCoreID()?"net_core1":"net_core0"},lane.id);
        }
        const bool warm=net->handle;
        result=get();
        if (!cache->cancel && (result==ESP_ERR_TIMEOUT ||
            (result>=0x50000+500 && result<0x50000+600) ||
            (warm && result==ESP_ERR_INVALID_RESPONSE))) {
            trace::Scope retry({"map","download",label?"cva_retry":"vec_retry"},lane.id);
            net->close();
            result=retry.result=get();
        }
        if (warm!=bool(net->handle)) cache->live+=warm?-1:1;
        trace::finish(lane,result,result?-1:int(size));
    }
    static void loop(void *arg)
    {
        auto &l=*static_cast<Lane *>(arg);
        for (;;) {
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            if (l.state==3) break;
            if (l.state!=1) continue;
            l.request();
            l.state=2;
        }
        l.state=4;
        vTaskDeleteWithCaps(nullptr);
    }
    void submit()
    {
        if (!task) { request(); state=2; return; }
        state=1;
        xTaskNotifyGive(task);
    }
    void close()
    {
        if (task) {
            state=3;
            xTaskNotifyGive(task);
            while (state!=4) vTaskDelay(1);
        }
        cache->memory.drop(tmp,work);
    }
};
int lanes(Cache &c,Pool &pool,Lane *jobs,const Key &key,int wanted,uint32_t parent)
{
    int n=0;
    for (;n<wanted && n<(pool.pending?2:3);++n) {
        if (n && (heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<(144+n*48)*1024u ||
            heap_caps_get_free_size(MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL)<(112+n*48)*1024u ||
            !c.memory.room(work+bytes))) break;
        auto &l=jobs[n];
        l.cache=&c;
        l.number=n;
        l.net=&pool.clients[n];
        l.key=key;
        l.tmp=allocate(c,work);
        if (!l.tmp) break;
        if (xTaskCreatePinnedToCoreWithCaps(Lane::loop,"tdt_http",12288,&l,2,&l.task,tskNO_AFFINITY,
                MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
            l.task=nullptr;
            if (!n) return 1;
            l.close();
            break;
        }
    }
    if (n<wanted && n<3) pool.trim(n?n:1,parent,"net_trim_limit");
    return n;
}

// Publish ready bases in completion order. Labels use a single copy-on-write
// slot. The UI acknowledges the exchange before the loader recycles old pixels.
esp_err_t publish(Cache &c,Lane &l,Decoder &decoder,uint32_t parent,uint8_t *&spare,bool local=false)
{
    if (l.result) return l.result;
    Slot out{};
    out.parent=parent;
    out.tile=l.tile;
    {
        trace::Scope alloc({"map","cache","map_pixels"},parent);
        out.pixels=spare?spare:allocate(c,bytes);
        spare=nullptr;
        if (!out.pixels) return alloc.result=ESP_ERR_NO_MEM;
    }
    if (l.label) memcpy(out.pixels,c.slots[l.index].pixels,bytes);
    // PNG unpack compacts IDAT in place. Stage the original response first,
    // but never commit it until the decoder has accepted the complete image.
    auto *raw=local?nullptr:c.disk.stage(store::key(c.style,l.label,l.tile),l.tmp,l.size,parent);
    auto err=decoder.run(out,l.tmp,l.size,l.label);
    c.disk.accept(raw,!err,parent);
    if (!err && !c.shutdown && (!l.label || !c.cancel)) {
        if (!l.label) {
            int at=c.ready;
            if (local && at!=l.index) c.slots[l.index]=c.slots[at];
            c.slots[at]=out;
            stage_base(c,c.slots[at]);
            c.ready=at+1;
            return ESP_OK;
        }
        out.complete=true;
        if (!c.mosaic.published && c.mosaic.dst) c.mosaic.copy(out);
        c.replacement=out;
        c.handoff=l.index;
        while (c.handoff!=-1) {
            int expected=l.index;
            if (c.cancel && c.handoff.compare_exchange_strong(expected,-1)) {
                err=ESP_ERR_INVALID_STATE;
                break;
            }
            vTaskDelay(1);
        }
        out=c.replacement;
        c.replacement={};
    }
    // The UI has detached the old RGB tile before acknowledging the swap.
    if (l.label && !err && !c.cancel) spare=out.pixels;
    else c.memory.drop(out.pixels,bytes);
    return err;
}

bool delay_labels(const Cache &c)
{
    auto until=c.labels_after.load();
    return until && int32_t(until-uint32_t(esp_timer_get_time()/1000))>0;
}
esp_err_t phase(Cache &c,Lane *jobs,int n,Decoder &decoder,bool label,uint32_t parent,trace::Operation *first=nullptr)
{
    trace::Scope stage({"map","cache",label?"map_labels":"map_bases"},parent);
    const int count=label?c.ready.load():c.count.load();
    int next=label?0:c.ready.load(),busy=0;
    esp_err_t error=ESP_OK;
    uint8_t *spare=nullptr;
    trace::Operation ops[3]{};
    while (busy || (!c.cancel && next<count)) {
        int live=c.live;
        publish(c,live?Link::Downloading:Link::Connecting,live);
        bool progressed=false;
        for (int i=0;i<n;++i) {
            auto &l=jobs[i];
            if (l.state==2) {
                // A new viewport stops dispatch, not an HTTP response in flight.
                bool drain=c.cancel && !l.label && !c.shutdown;
                auto e=(c.shutdown || (c.cancel && l.label))?ESP_ERR_INVALID_STATE:
                    publish(c,l,decoder,ops[i].id,spare);
                if (drain) {
                    trace::Scope saved({"map","cache","map_drain"},ops[i].id);
                    saved.result=e;
                }
                if (first && first->id && c.ready) trace::finish(*first,ESP_OK);
                trace::finish(ops[i],e);
                if (e && (!error || e==ESP_ERR_NO_MEM)) error=e;
                l.state=0;
                --busy;
                progressed=true;
            }
            if (l.state!=0 || c.cancel) continue;
            if (label && (c.waiting_labels=delay_labels(c))) continue;
            while (label && next<count && c.slots[next].complete) ++next;
            if (next>=count) continue;
            ops[i]=trace::begin({"map","cache",label?"map_label_tile":"map_tile"},stage.id());
            l.parent=ops[i].id;
            l.index=next++;
            l.tile=c.slots[l.index].tile;
            l.label=label;
            l.submit();
            ++busy;
            progressed=true;
        }
        if (!progressed && (busy || (label && next<count))) vTaskDelay(1);
    }
    c.waiting_labels=false;
    c.memory.drop(spare,bytes);
    if (first && first->id) trace::finish(*first,c.cancel?ESP_ERR_INVALID_STATE:error);
    return stage.result=c.cancel?ESP_ERR_INVALID_STATE:error;
}

// Sample the leading edge, center first. Only borrow idle, connected lanes.
void prefetch(Cache &c,Lane *jobs,int n,Decoder &decoder,uint32_t parent)
{
    int count=c.count;
    if (c.cancel || !count || count!=c.ready) return;
    const int dx=c.ahead_x,dy=c.ahead_y;
    const bool forward=dx || dy;
    if (c.cruise && (!forward || !c.look_pixels)) return;
    // Rotated coverage is circular. Select the exposed boundary of each
    // row/column instead of requiring it to touch the bounding square.
    int active=0;
    store::Window window;
    bool local[3]{};
    int predicted[3]={-1,-1,-1};
    for (int i=0;i<count && active<n && !c.cancel;++i) {
        if (!c.memory.room((active+1)*bytes)) break;
        Tile tile=c.slots[i].tile;
        int width=1<<tile.z;
        int step=dx;
        if (!forward) {
            if (tile.top>278 || tile.top+side<=278) continue;
            step=tile.left<=0?-1:1;
        }
        const int px=c.rotate?rotation_radius-512:0,py=c.rotate?rotation_radius-278:0;
        if (!(forward && c.rotate) && ((step<0 && tile.left>-px) || (step>0 && tile.left+side<1024+px) ||
            (dy<0 && tile.top>-py) || (dy>0 && tile.top+side<556+py))) continue;
        tile.x=(tile.x+width+step)%width;
        tile.y+=dy;
        if (tile.y<0 || tile.y>=width) continue;
        bool cached=false;
        for (int j=0;j<count+c.retained;++j) {
            auto &old=c.slots[j].tile;
            if (old.z==tile.z && old.x==tile.x && old.y==tile.y) cached=true;
        }
        if (cached || !jobs[active].net->handle) continue;
        if (count+c.retained+active>=Cache::capacity && !c.retained) break;
        auto &l=jobs[active++];
        l.tile=tile;
        l.label=false;
        l.parent=parent;
        if (!c.bypass && c.disk.lookup(window,store::key(c.style,false,tile),l.tmp,l.size,parent)) {
            local[active-1]=true;
            l.result=ESP_OK;
            l.state=2;
        } else if (!c.cancel) l.submit();
        else { --active; break; }
    }
    // Reserve once, otherwise filling a full cache would evict the preceding prediction.
    while (c.retained && count+c.retained+active>Cache::capacity) evict(c);
    for (int i=0;i<active;++i) {
        auto &l=jobs[i];
        while (l.state!=2) vTaskDelay(1);
        if (!c.shutdown && !l.result) {
            Slot s{};
            s.tile=l.tile;
            s.parent=parent;
            s.pixels=c.memory.take(bytes);
            if (s.pixels) {
                auto *raw=local[i]?nullptr:c.disk.stage(store::key(c.style,false,l.tile),l.tmp,l.size,parent);
                auto err=decoder.run(s,l.tmp,l.size,false);
                c.disk.accept(raw,!err,parent);
                if (!err) {
                    trace::Scope put({"map","cache","map_ahead_put"},parent);
                    s.predicted=true;
                    predicted[i]=count+c.retained;
                    c.slots[count+c.retained++]=s;
                }
                else c.memory.drop(s.pixels,bytes);
            }
        }
        l.state=0;
    }
    // Finish visible labels first. Only composite into private L1 tiles;
    // a malformed/aborted label must not leave a partially painted base.
    if (!c.cruise || delay_labels(c) || c.cancel || c.shutdown) return;
    for (int i=0;i<count;++i) if (!c.slots[i].complete) return;
    for (int i=0;i<active && !c.cancel && !c.shutdown;++i) {
        if (predicted[i]<0 || c.touching || !c.memory.room(bytes)) continue;
        auto &l=jobs[i];
        l.label=true;
        local[i]=c.disk.lookup(window,store::key(c.style,true,l.tile),l.tmp,l.size,parent);
        if (local[i]) { l.result=ESP_OK; l.state=2; }
        else if (l.net->handle && !c.cancel) l.submit();
    }
    for (int i=0;i<active;++i) {
        auto &l=jobs[i];
        if (!l.state) continue;
        while (l.state!=2) vTaskDelay(1);
        l.state=0;
        if (c.cancel || c.shutdown || l.result || predicted[i]<0) continue;
        auto &base=c.slots[predicted[i]];
        Slot overlay=base;
        overlay.pixels=c.memory.take(bytes);
        if (!overlay.pixels) continue;
        memcpy(overlay.pixels,base.pixels,bytes);
        auto *raw=local[i]?nullptr:c.disk.stage(store::key(c.style,true,l.tile),l.tmp,l.size,parent);
        auto err=decoder.run(overlay,l.tmp,l.size,true);
        c.disk.accept(raw,!err,parent);
        if (!err && !c.cancel && !c.shutdown) {
            c.memory.drop(base.pixels,bytes);
            overlay.complete=true;
            base=overlay;
        } else c.memory.drop(overlay.pixels,bytes);
    }
}

// Look up bases before requiring a key, a network connection or a valid clock.
// After a hit, displace the first pending miss into the vacated slot. This
// keeps the visible prefix contiguous for the UI and misses available to HTTP.
void local_phase(Cache &c,Decoder &decoder,uint8_t *tmp,bool labels,uint32_t parent)
{
    if (c.bypass || c.cancel) return;
    trace::Scope phase({"map","storage",labels?"map_local_labels":"map_local_bases"},parent);
    store::Window window;
    Lane l{};
    l.label=labels;
    l.tmp=tmp;
    uint8_t *spare=nullptr;
    const int end=labels?c.ready.load():c.count.load();
    for (int i=labels?0:c.ready.load();i<end && !c.cancel;++i) {
        auto &slot=c.slots[i];
        if (labels && (slot.complete || slot.checked)) continue;
        if (labels) {
            while (!c.cancel && delay_labels(c)) {
                c.waiting_labels=true;
                vTaskDelay(1);
            }
            c.waiting_labels=false;
            if (c.cancel) break;
            slot.checked=true;
        }
        l.tile=slot.tile;
        l.index=i;
        if (!c.disk.lookup(window,store::key(c.style,labels,l.tile),tmp,l.size,phase.id())) continue;
        if (c.cancel) break;
        trace::Scope hit({"map","storage",labels?"map_local_label":"map_local_tile"},phase.id());
        hit.result=publish(c,l,decoder,hit.id(),spare,true);
        if (hit.result==ESP_ERR_NO_MEM) break;
    }
    c.memory.drop(spare,bytes);
    if (c.cancel) phase.result=ESP_ERR_INVALID_STATE;
}
bool local_view(Cache &c,uint32_t parent)
{
    if (c.bypass || c.cancel) return false;
    auto card=storage::view();
    if (!card.attached() && !c.disk.head) { c.disk.state=-1; return false; }
    if (card.attached()) {
        auto clk=trace::begin({"map","storage","map_tf_khz"},parent);
        trace::finish(clk,ESP_OK,int(card.khz));
    }
    auto *tmp=allocate(c,work);
    if (!tmp) return false;
    c.step=Step::Loading;
    Decoder decoder(c);
    decoder.open(parent);
    local_phase(c,decoder,tmp,false,parent);
    // Missing visible bases must not wait behind the 350 ms label gate while dragging.
    if (c.ready==c.count || !wifi::view(0).ip[0])
        local_phase(c,decoder,tmp,true,parent);
    decoder.close(parent);
    c.memory.drop(tmp,work);
    if (c.cancel || c.ready!=c.count) return false;
    for (int i=0;i<c.ready;++i) if (!c.slots[i].complete) return false;
    c.step=Step::Complete;
    trace::Scope full({"map","storage","map_local_full"},parent);
    return true;
}

esp_err_t load_tiles(Cache &c,const Key &key,uint32_t parent,Pool &pool,int count)
{
    Lane jobs[3]{};
    int n=0,missing=count-c.ready;
    for (int i=0;i<c.ready;++i) if (!c.slots[i].complete) ++missing;
    {
        trace::Scope alloc({"map","cache","map_scratch"},parent);
        n=lanes(c,pool,jobs,key,missing,alloc.id());
        if (!n) { c.step=Step::Memory; return alloc.result=ESP_ERR_NO_MEM; }
    }
    c.live=0;
    for (auto &client:pool.clients) if (client.handle) ++c.live;
    c.workers=n;
    c.memory.acquire_fast(parent);
    Decoder decoder(c);
    decoder.open(parent);
    if (n==1 && missing>1) { trace::Scope single({"map","cache","map_single"},parent); }
    auto first=trace::begin({"map","cache","map_first"},parent);
    if (c.ready) trace::finish(first,ESP_OK);
    auto base=phase(c,jobs,n,decoder,false,parent,&first);
    bool ahead=!base && !c.cancel && (c.ahead_x || c.ahead_y) && delay_labels(c);
    if (ahead) {
        trace::Scope t({"map","cache","map_prefetch"},parent);
        c.predicting=true;
        prefetch(c,jobs,n,decoder,t.id());
        c.predicting=false;
        if (c.cancel) t.result=ESP_ERR_INVALID_STATE;
    }
    if (!c.cancel && c.ready) local_phase(c,decoder,jobs[0].tmp,true,parent);
    esp_err_t labels=ESP_OK;
    if (!c.cancel && c.ready) labels=phase(c,jobs,n,decoder,true,parent);
    if (!ahead && !base && !labels && !c.cancel && !c.shutdown) {
        trace::Scope t({"map","cache","map_prefetch"},parent);
        c.predicting=true;
        prefetch(c,jobs,n,decoder,t.id());
        c.predicting=false;
        if (c.cancel) t.result=ESP_ERR_INVALID_STATE;
    }
    if (!base && !labels && !c.cancel && !c.shutdown && !delay_labels(c) && esp_timer_get_time()>=c.prior.next_save) {
        c.writing=true;
        c.saved=write_preview(c,jobs[0].tmp)==ESP_OK?1:-1;
        c.writing=false;
        c.prior.next_save=esp_timer_get_time()+30000000;
    }
    c.workers=0;
    decoder.close(parent);
    {
        trace::Scope t({"map","cache","map_tmp_free"},parent);
        for (int i=0;i<n;++i) jobs[i].close();
        c.memory.release_fast(parent);
    }
    if (c.cancel) return ESP_ERR_INVALID_STATE;
    auto error=base?base:labels;
    c.step=error==ESP_ERR_NO_MEM?Step::Memory:base?Step::Base:labels?Step::Labels:Step::Complete;
    return error;
}

esp_err_t fetch(Cache &c,const Key &key,uint32_t parent,Pool &pool)
{
    c.step=Step::Network;
    if (!wifi::view(0).ip[0]) publish(c,Link::Offline);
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
    if (time(nullptr)<1704067200) publish(c,Link::Clock);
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
    auto radio=wifi::view(0);
    memcpy(pool.ip,radio.ip,sizeof pool.ip);
    memcpy(pool.ssid,radio.connected,sizeof pool.ssid);
    int live=pool.inspect(c);
    c.live=live;
    publish(c,live?Link::Downloading:Link::Connecting,live);
    return load_tiles(c,key,parent,pool,count);
}
esp_err_t run(Cache &c,uint32_t parent,Pool &pool)
{
    if (!c.prior.tried) {
        c.prior.tried=true;
        c.reading=true;
        read_preview(c);
        c.reading=false;
    }
    if (local_view(c,parent)) return ESP_OK;
    if (c.cancel) return ESP_ERR_INVALID_STATE;
    c.step=Step::Key;
    Key key{};
    auto err=load(key,parent);
    if (err || c.cancel) return err?err:ESP_ERR_INVALID_STATE;
    if (pool.acquired && pool.ip[0] && !pool.online()) pool.trim(0,parent,"net_trim_link");
    c.step=Step::Network;
    if (!pool.acquired) {
        trace::Scope t({"map","wifi","map_acquire"},parent);
        err=t.result=wifi::acquire(pool.token);
        if (err) return err;
        pool.acquired=true;
    }
    return fetch(c,key,parent,pool);
}
void worker(void *arg)
{
    auto &c=*static_cast<Cache *>(arg);
    Pool pool{};
    if (!c.shutdown) {
        trace::Scope op({"map","wifi","map_acquire"},c.parent);
        op.result=wifi::acquire(pool.token);
        pool.acquired=op.result==ESP_OK;
    }
    for (;;) {
        {
            trace::Scope t({"map","cache","map_load"},c.parent);
            trace::Scope source({"map","cache",c.style==Style::Satellite?"map_load_img":
                                  c.style==Style::Terrain?"map_load_ter":"map_load_vec"},t.id());
            auto &m=c.mosaic;
            Mosaic::Span span{};
            if (!c.cancel && !c.shutdown && m.client && m.move && m.source) {
                span=m.overlap(c.slots,c.hits,c.camera);
                if (span.w) {
                    trace::Scope copy({"map","render","map_pack"},source.id());
                    const auto begin=esp_timer_get_time();
                    copy.result=m.move(m.client,m.source,m.dst,span);
                    m.elapsed.fetch_add(uint32_t(esp_timer_get_time()-begin));
                    if (copy.result!=ESP_OK) {
                        trace::Scope fault({"map","render","map_ppa_fail"},copy.id());
                        fault.result=copy.result;
                        span={};
                        m.client=nullptr;
                    }
                }
            }
            m.source=nullptr;
            for (int i=0;i<c.hits && !c.cancel;++i) {
                const auto &slot=c.slots[i];
                const int x=slot.tile.left-m.left,y=slot.tile.top-m.top;
                stage_base(c,slot,x>=span.x && x<span.x+span.w && y>=span.y && y<span.y+span.h);
            }
            c.result=t.result=source.result=(c.step==Step::Complete ? ESP_OK : run(c,source.id(),pool));
            if (!build_preview(c)) c.memory.drop(c.prior.next,Preview::bytes);
            if (c.cancel) {
                c.step=Step::Cancelled;
                trace::Scope stop({"map","cache","map_cancel"},t.id());
            }
        }
        c.service=2;
        c.done=true;
        const auto since=esp_timer_get_time();
        int checks=0;
        auto idle_since=since;
        uint32_t activity=c.activity.load();
        c.disk.flushing=false;
        while (c.service==2) {
            auto age=esp_timer_get_time()-since;
            // Use one snapshot through teardown. A late shutdown must not skip
            // joining the handshake task or releasing the pool's WiFi demand.
            const bool stopping=c.shutdown.load();
            if (stopping || !(checks++%10) || pool.pending==2) pool.maintain(c);
            if (!stopping && !pool.pending) c.flush_log(false);
            if (stopping) {
                c.flush_log(true);
                if (pool.pending) { vTaskDelay(pdMS_TO_TICKS(30)); continue; }
                store::Stop tail{c.service,c.shutdown,c.touching,c.cancel,c.activity,activity,esp_timer_get_time()+3000000};
                while (c.disk.head && !tail.paused()) {
                    unsigned before=c.disk.used;
                    c.disk.flush(tail,c.parent);
                    if (before==c.disk.used) break;
                }
                c.disk.clear(c.parent);
            } else if (c.disk.head) {
                const auto now=esp_timer_get_time();
                const auto serial=c.activity.load();
                if (activity!=serial || c.touching || c.cancel || c.service!=2) {
                    activity=serial;
                    idle_since=now;
                    c.disk.flushing=false;
                } else if (c.disk.due((now-idle_since)/1000000,c.parent)) {
                    c.disk.flush({c.service,c.shutdown,c.touching,c.cancel,c.activity,activity,0},c.parent);
                    if (c.disk.state<0) {
                        c.disk.flushing=false;
                        idle_since=esp_timer_get_time();
                    }
                }
            }
            if (stopping && !c.disk.head) {
                int idle=2;
                if (c.service.compare_exchange_strong(idle,0)) {
                    vTaskDeleteWithCaps(nullptr);
                    return;
                }
                break;
            }
            if (age>=30000000 && (pool.clients[1].handle || pool.clients[2].handle)) {
                for (int i=1;i<3 && !pool.clients[0].handle;++i) {
                    pool.clients[0].handle=pool.clients[i].handle;
                    pool.clients[i].handle=nullptr;
                }
                pool.trim(1,c.parent,"net_trim_idle");
                publish(c,Link::Idle,1);
            }
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }
}
}
esp_err_t start(Cache &c,Camera camera,bool force)
{
    trace::Scope t({"map","core","map_plan"},c.parent);
    c.prior.fresh=false;
    Tile tiles[limit];
    int n=plan(camera,tiles,c.rotate),hits=0;
    // Only fill unused space in the existing 5x4 sheet. Append after visible
    // tiles, never extend a rotated grid or exceed its memory reservation.
    if (!c.rotate && c.cruise && c.look_pixels>0 && n &&
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)>10u*1024*1024) {
        int l=tiles[0].left,r=l,u=tiles[0].top,b=u;
        for (int i=1;i<n;++i) {
            l=std::min(l,tiles[i].left); r=std::max(r,tiles[i].left);
            u=std::min(u,tiles[i].top); b=std::max(b,tiles[i].top);
        }
        const int dx=c.ahead_x,dy=c.ahead_y,cols=(r-l)/side+1,rows=(b-u)/side+1;
        const bool extra=(dx && cols<5 && (dx>0?r+side-1024:-l)<c.look_pixels) ||
                         (dy && rows<4 && (dy>0?b+side-556:-u)<c.look_pixels);
        const int width=1<<camera.z;
        if (extra && width>=8) {
            const int visible=n;
            for (int i=0;i<visible && n<20;++i) {
                auto t=tiles[i];
                if (dx && t.left!=(dx>0?r:l)) continue;
                if (dy && t.top!=(dy>0?b:u)) continue;
                t.y+=dy;
                if (t.y<0 || t.y>=width) continue;
                t.x=(t.x+dx+width)%width;
                t.left+=dx*side; t.top+=dy*side;
                tiles[n++]=t;
            }
        }
    }
    // Partition hits ahead of misses without copying pixel buffers.
    for (int i=0;i<n;++i) {
        int found=-1;
        if (!force) for (int j=hits;j<c.count.load()+c.retained;++j) {
            auto &s=c.slots[j];
            if (s.pixels && s.tile.z==camera.z && s.tile.x==tiles[i].x && s.tile.y==tiles[i].y) {
                found=j;
                break;
            }
        }
        if (found<0) continue;
        auto old=c.slots[hits];
        c.slots[hits]=c.slots[found];
        c.slots[found]=old;
        if (c.slots[hits].predicted) {
            trace::Scope used({"map","cache","map_ahead_hit"},t.id());
            c.slots[hits].predicted=false;
        }
        c.slots[hits].checked=false;
        c.slots[hits].tile=tiles[i];
        tiles[i]=tiles[hits++];
    }
    // Hits stay pinned. Order only missing tiles, keeping the vehicle visible
    // before fetching the leading edge. No extra tile buffers or requests.
    if ((c.ahead_x || c.ahead_y) && n>hits+1) {
        auto rank=[&](const Tile &tile) {
            int x=tile.left+128-512,y=tile.top+128-278;
            if (!c.rotate && (tile.left>=1024 || tile.left+side<=0 ||
                              tile.top>=556 || tile.top+side<=0)) return 10000000;
            if (std::abs(x)<=128 && std::abs(y)<=128) return -1;
            const int bias=c.cruise?std::min(192,c.look_pixels):160;
            x-=c.ahead_x*bias;
            y-=c.ahead_y*bias;
            return x*x+y*y;
        };
        for (int i=hits+1;i<n;++i) {
            Tile tile=tiles[i];
            int j=i;
            while (j>hits && rank(tiles[j-1])>rank(tile)) { tiles[j]=tiles[j-1]; --j; }
            tiles[j]=tile;
        }
    }
    auto l1=trace::begin({"map","cache","map_l1"},t.id());
    trace::finish(l1,ESP_OK,hits);
    auto need=trace::begin({"map","cache","map_needed"},t.id());
    trace::finish(need,ESP_OK,n);
    if (hits) { trace::Scope hit({"map","cache","map_hit"},t.id()); }
    // Compact unused tiles, preferring those from the most recent viewport.
    int keep=0;
    for (int i=hits;i<Cache::capacity;++i) {
        auto &old=c.slots[i];
        if (!old.pixels) continue;
        if (force || n+keep>=Cache::capacity)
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
    c.hits=hits;
    c.mosaic.begin(c.slots,n);
    c.ready=hits;
    if (c.prior.next && !c.memory.room((n-hits)*bytes+work))
        c.memory.drop(c.prior.next,Preview::bytes);
    while (c.retained && !c.memory.room((n-hits)*bytes+work)) evict(c);
    c.disk.hits=0;
    c.saved=0;
    c.result=ESP_OK;
    c.cancel=false;
    bool complete=hits==n;
    for (int i=0;i<hits;++i) complete=complete && c.slots[i].complete;
    // Publish L1 hits immediately. CPU1 still builds the sheet and transition preview.
    c.step=complete && c.service ? Step::Complete : Step::Key;
    c.done=false;
    if (c.service.exchange(1)==2) return ESP_OK;
    if (xTaskCreatePinnedToCoreWithCaps(worker,"map_load",12288,&c,2,nullptr,1,
            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS) return ESP_OK;
    c.step=Step::Memory;
    c.service=0;
    c.done=true;
    return t.result=c.result=ESP_ERR_NO_MEM;
}
void clear(Cache &c)
{
    for (auto &s:c.slots) { c.memory.drop(s.pixels,bytes); s={}; }
    c.retained=0;
    c.prior.available=false;
    c.prior.tried=false;
    c.memory.drop(c.prior.pixels,Preview::bytes);
    c.memory.drop(c.prior.next,Preview::bytes);
    c.prior.fresh=false;
    c.disk.clear(c.parent);
    c.memory.report(c.parent);
}
}
