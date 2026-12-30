#include "pack.hpp"
#include "map_decode.hpp"
#include "v2_storage.hpp"
#include "v2_trace.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <cstring>
#include <new>

namespace v2::maps::store {
namespace {
constexpr unsigned MiB=1024*1024, ceiling=6*MiB;
constexpr unsigned idle_seconds(unsigned bytes,bool driving=false)
{
    if (driving && bytes>=2*MiB) return bytes>=4*MiB?5:60;
    return bytes>=4*MiB?3:bytes>=2*MiB?10:bytes>=MiB?20:bytes>=MiB/2?30:60;
}
static_assert(idle_seconds(MiB/2-1)==60 && idle_seconds(MiB/2)==30);
static_assert(idle_seconds(MiB-1)==30 && idle_seconds(MiB)==20);
static_assert(idle_seconds(2*MiB-1)==20 && idle_seconds(2*MiB)==10);
static_assert(idle_seconds(4*MiB-1)==10 && idle_seconds(4*MiB)==3);
static_assert(idle_seconds(2*MiB-1,true)==20 && idle_seconds(2*MiB,true)==60);
static_assert(idle_seconds(4*MiB-1,true)==60 && idle_seconds(4*MiB,true)==5);
constexpr bool cooling(bool driving,unsigned bytes,int64_t now,int64_t until)
{
    return driving && bytes<2*MiB && now<until;
}
static_assert(cooling(true,MiB,60,180) && !cooling(true,MiB,180,180));
static_assert(!cooling(false,MiB,60,180) && !cooling(true,2*MiB,60,180));
constexpr unsigned caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
void value(const char *name,unsigned n,uint32_t parent)
{
    auto op=trace::begin({"map","storage",name},parent);
    trace::finish(op,ESP_OK,int(n));
}
}
void *reserve(size_t bytes)
{
    if (heap_caps_get_free_size(caps)<4*MiB+bytes || heap_caps_get_largest_free_block(caps)<bytes)
        return nullptr;
    return heap_caps_malloc(bytes,caps);
}
bool Stop::paused() const
{
    if (deadline) return esp_timer_get_time()>=deadline;
    return service!=2 || shutdown || touching || cancel || activity.load()!=snapshot;
}
Item *Store::stage(Key k,const uint8_t *src,size_t n,uint32_t parent)
{
    if (!n || n>input_limit) return nullptr;
    if (!storage::view().attached()) { state=-1; return nullptr; }
    size_t cost=n+sizeof(Item);
    // Leave space for visible pixels and the pack transaction in addition to the system floor.
    void *p=(used+cost<=ceiling && heap_caps_get_free_size(caps)>=4*MiB+quantum*4+cost)?reserve(cost):nullptr;
    if (!p) {
        state=-3;
        value("map_tf_skip",n,parent);
        return nullptr;
    }
    auto *it=new(p) Item{nullptr,k,uint32_t(n),false};
    memcpy(it->data(),src,n);
    return it;
}
void Store::accept(Item *it,bool ok,uint32_t parent)
{
    if (!it) return;
    if (!ok) { heap_caps_free(it); return; }
    Item **link=&head;
    Item *prev=nullptr;
    while (*link) {
        auto *old=*link;
        if (old->key.same(it->key)) {
            *link=old->next;
            if (tail==old) tail=prev;
            used-=old->cost();
            --count;
            heap_caps_free(old);
            break;
        }
        prev=old;
        link=&old->next;
    }
    if (tail) tail->next=it;
    else head=it;
    tail=it;
    ++count;
    unsigned bytes=(used+=it->cost());
    if (bytes>peak) peak=bytes;
    if (state==-3) state=0;
    value("map_tf_queue",bytes,parent);
    if (count==1 || count%32==0) value("map_tf_count",count,parent);
}
bool Store::lookup(Window &window,Key k,uint8_t *dst,size_t &size,uint32_t parent)
{
    for (auto *it=head;it;it=it->next) if (it->key.same(k)) {
        size=it->size;
        memcpy(dst,it->data(),size);
        value("map_l2_hit",size,parent);
        return true;
    }
    if (!storage::view().attached()) { state=-1; return false; }
    state=1;
    auto op=trace::begin({"map","storage","map_tf_read"},parent);
    size=0;
    auto result=read_pack(window,k,dst,size,op.id);
    bool miss=result==ESP_ERR_NOT_FOUND;
    // A refused claim with the card still ready means another holder (font load) owns the files.
    state=result==ESP_ERR_INVALID_STATE?(storage::view().state==storage::State::Ready?-4:-1):result && !miss?-2:0;
    trace::finish(op,miss?ESP_OK:result,int(size));
    if (!result) ++hits;
    return result==ESP_OK;
}
bool Store::due(int64_t idle,uint32_t parent)
{
    if (!head) return false;
    if (flushing) return true;
    const auto bytes=used.load();
    const bool road=driving.load();
    const auto now=esp_timer_get_time();
    if (idle<idle_seconds(bytes,road) || now<retry_after || cooling(road,bytes,now,small_after))
        return false;
    small_batch=bytes<2*MiB;
    trace::Scope trigger({"map","storage",!road?"map_tf_idle":
        small_batch?"map_tf_small":"map_tf_road"},parent);
    flushing=true;
    return true;
}
void Store::flush(const Stop &stop,uint32_t parent)
{
    if (!head || stop.paused()) return;
    state=2;
    auto op=trace::begin({"map","storage","map_tf_batch"},parent);
    unsigned bytes=0;
    auto result=write_pack(head,stop,op.id,bytes);
    bool yield=result==ESP_ERR_TIMEOUT && stop.paused();
    trace::finish(op,yield?ESP_OK:result,result?0:int(bytes));
    if (yield) { trace::Scope paused({"map","storage","map_tf_pause"},parent); }
    const bool bad=result==ESP_ERR_INVALID_CRC || result==ESP_ERR_INVALID_SIZE;
    const auto group=head->key;
    unsigned skipped=0;
    state=!result || yield?0:bad?-2:result==ESP_ERR_INVALID_STATE && storage::view().state==storage::State::Ready?-4:-1;
    Item **link=&head;
    tail=nullptr;
    while (*link) {
        Item *it=*link;
        if ((it->staged && !result) || (bad && it->key.samePack(group))) {
            if (bad) skipped+=it->cost();
            *link=it->next;
            used-=it->cost();
            --count;
            heap_caps_free(it);
        } else {
            it->staged=false;
            tail=it;
            link=&it->next;
        }
    }
    if (!result && small_batch && !stop.deadline) small_after=esp_timer_get_time()+180000000;
    if (result && !yield && !bad) retry_after=esp_timer_get_time()+5000000;
    if (skipped) value("map_tf_drop",skipped,parent);
    if (!head) flushing=false;
}
void Store::clear(uint32_t parent)
{
    if (head) value("map_tf_drop",used,parent);
    while (head) {
        auto *it=head;
        head=it->next;
        heap_caps_free(it);
    }
    tail=nullptr;
    flushing=false;
    count=0;
    used=0;
    if (peak) value("map_tf_peak",peak,parent);
    peak=0;
}
}
