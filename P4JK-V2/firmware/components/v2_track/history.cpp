#include "track.hpp"
#include "map_core.hpp"
#include <cmath>
#include <ctime>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
namespace v2::track {
namespace {
struct Window { double x,y,r; };
struct List { Dot dots[3072]; unsigned count; };
struct Reader {
    Block block;
    Cursor cursor;
    int from,today;
    Window box;
    uint64_t session;
    uint32_t next;
    List list;
};
std::atomic_flag guard=ATOMIC_FLAG_INIT;
std::atomic<bool> visible{},dirty{};
Window goal{};
List *front{};
Reader *reader{};
constexpr int unit=1<<29;
int today{};
bool overlaps(const Header &h)
{
    const auto &w=reader->box;
    auto nw=maps::project(h.west/1e7,h.north/1e7,18);
    auto se=maps::project(h.east/1e7,h.south/1e7,18);
    if (nw.y>w.y+w.r || se.y<w.y-w.r) return false;
    const double span=(double(h.east)-h.west)/3.6e9;
    return span>=0.5 || std::abs(std::remainder(nw.x+span/2-w.x,1.0))<=w.r+span/2;
}
uint64_t session{};
uint32_t following{},processed{};
bool append(List &l,const Point &p,unsigned age,bool cut,Window w)
{
    auto a=maps::project(p.lon/1e7,p.lat/1e7,18);
    const double dx=std::remainder(a.x-w.x,1.0);
    if (std::abs(dx)>w.r || std::abs(a.y-w.y)>w.r) return false;
    Dot d{int32_t(a.x*unit),int32_t(a.y*unit),uint8_t(age),cut || bool(p.cut)};
    if (l.count && !d.cut) {
        auto &last=l.dots[l.count-1];
        double min=w.r*unit/600;
        if (std::abs(last.x-d.x)<min && std::abs(last.y-d.y)<min) return true;
        // Merge short straight runs within one screen pixel. Retain bends and reversals.
        if (l.count>=2 && !last.cut && last.age==age) {
            const auto &a0=l.dots[l.count-2];
            double x=last.x-a0.x,y=last.y-a0.y,u=d.x-last.x,v=d.y-last.y;
            double cross=x*v-y*u;
            if (x*u+y*v>0 && x*x+y*y<min*min*64 &&
                cross*cross<min*min*0.20*((x+u)*(x+u)+(y+v)*(y+v))) {
                last=d;
                return true;
            }
        }
    }
    if (l.count==3072) {
        // Simplify in pairs, propagating cuts instead of joining unrelated trips.
        for (unsigned i=0;i<1536;i++) {
            auto b=l.dots[2*i+1];
            b.cut=b.cut || l.dots[2*i].cut;
            l.dots[i]=b;
        }
        l.count=1536;
    }
    l.dots[l.count++]=d;
    return true;
}
}
void invalidate_history() { dirty=true; }
void viewport(bool open,double x,double y,double radius,bool moving)
{
    interacting=moving;
    if (!open) {visible=false;return;}
    if (guard.test_and_set()) return;
    if (!visible || radius!=goal.r || std::abs(std::remainder(goal.x-x,1.0))>radius/3 ||
        std::abs(goal.y-y)>radius/3) {
        goal={x,y,radius};
        dirty=true;
    }
    visible=true;
    guard.clear();
}
uint32_t generation() {return revision.load();}
unsigned snapshot(Dot *out,unsigned capacity_out,uint32_t &rev)
{
    if (guard.test_and_set()) return UINT32_MAX;
    const unsigned n=front?front->count:0;
    const unsigned count=n<capacity_out?n:capacity_out;
    if (count) memcpy(out,front->dots+n-count,count*sizeof(Dot));
    rev=revision;
    guard.clear();
    return count;
}
void history(State &s,bool ending)
{
    if (ending || !visible || !(flags&Show)) {
        if (ending) { while (guard.test_and_set()) vTaskDelay(1); }
        else if (guard.test_and_set()) return;
        auto *old=front;
        front=nullptr;
        guard.clear();
        if (old || reader) {
            trace::Scope op({"track","history","trk_release"});
            heap_caps_free(old); heap_caps_free(reader);
            reader=nullptr; dirty=true; ++revision;
        }
        return;
    }
    const int64_t utc=int64_t(time(nullptr))*1000;
    if (utc<1577836800000LL) return;
    static uint32_t epoch{};
    if (epoch!=storage::font_epoch()) { epoch=storage::font_epoch(); dirty=true; }
    if (interacting) return;
    Window w;
    if (guard.test_and_set()) return;
    w=goal;
    guard.clear();
    if (dirty.exchange(false) || (!reader && today!=day(utc))) {
        if (!reader) reader=alloc<Reader>();
        if (!reader) {dirty=true;return;}
        reader->cursor={};reader->list.count=0;reader->box=w;
        reader->today=day(utc);reader->from=day(utc-86400000LL*(days-1));
        reader->next=0;reader->session=0;
    }
    if (reader) {
        auto &r=*reader;
        const auto yesterday=day(utc-86400000);
        for (int k=0;k<4;k++) {
            auto result=next(r.cursor,r.block,r.from,r.today,overlaps);
            if (result==Read::Again) {
                if (storage::view().attached()) return;
                result=Read::End;
            }
            if (result==Read::End) {
                auto *fresh=alloc<List>();
                if (!fresh) {heap_caps_free(reader);reader=nullptr;dirty=true;return;}
                memcpy(fresh,&r.list,sizeof(List));
                if (guard.test_and_set()) {heap_caps_free(fresh);return;}
                auto *old=front; front=fresh;
                guard.clear();
                heap_caps_free(old);
                session=r.session; following=r.next; processed=s.out; today=r.today;
                heap_caps_free(reader);reader=nullptr;
                ++revision;
                trace::point({"track","history","trk_read"},esp_timer_get_time(),0,ESP_OK,int(front->count));
                break;
            }
            if (result!=Read::Ok) {r.next=0;continue;}
            const auto &h=r.block.h;
            const unsigned age=r.cursor.day==r.today?(h.session==s.session?0:1):r.cursor.day==yesterday?2:3;
            for (unsigned i=0;i<h.count;i++) {
                const auto &p=r.block.rows[i];
                bool ok=append(r.list,p,age,r.session!=h.session || p.id!=r.next,r.box);
                r.session=h.session;r.next=ok?p.id+1:0;
            }
        }
    }
    if (!front || reader) return;
    if (session!=s.session) {session=s.session;following=0;}
    const unsigned end=s.in;
    unsigned first=processed;
    if (first<s.out) first=s.out;
    if (first>=end || guard.test_and_set()) return;
    for (unsigned i=first;i<end;i++) {
        auto &p=s.points[i%capacity];
        bool ok=append(*front,p,0,p.id!=following,w);
        following=ok?p.id+1:0;
    }
    processed=end;
    guard.clear();
    ++revision;
}
}
