#include "track.hpp"
#include "Detection.hpp"
#include "esp_random.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/idf_additions.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cmath>
#include <sys/time.h>
#include <new>

namespace v2::track {
std::atomic<unsigned> flags{7},days{3},color{},width{5},checked{},missing{},repaired{},revision{1};
std::atomic<bool> paused,manual_sync;
std::atomic<bool> reload{true},sync_now{},interacting{},online{},configured{},busy{},failed{},live{},changed{};
std::atomic<uint32_t> last{};
std::atomic<bool> gap{};
State *state{};
namespace {
std::atomic<bool> ending{},running{},ready{};
std::atomic<unsigned> queued{},lost_count{};
std::atomic_flag writing=ATOMIC_FLAG_INIT;
struct Producer {
    ~Producer(){writing.clear();}
};
int64_t seen{},stopped{},last_time{};
int32_t lat{},lon{};
bool cut=true;
bool settings(bool write)
{
    if (nvs_flash_init()!=ESP_OK) return false;
    nvs_handle_t h{};
    auto err=nvs_open("track",write?NVS_READWRITE:NVS_READONLY,&h);
    if (err) return !write && err==ESP_ERR_NVS_NOT_FOUND;
    uint32_t value=flags.load()|(days.load()<<8)|(color.load()<<16)|(width.load()<<24);
    if (write) {
        err=nvs_set_u32(h,"options",value);
        if (!err) err=nvs_commit(h);
    } else if (!(err=nvs_get_u32(h,"options",&value))) {
        flags=value&7;
        unsigned d=(value>>8)&255;
        days=(d==1 || d==7 || d==30)?d:3;
        color=(value>>16)%256%3;
        width=(value>>24)>=3 && (value>>24)<=7?value>>24:5;
    }
    nvs_close(h);
    return !err || (!write && err==ESP_ERR_NVS_NOT_FOUND);
}
void worker(void *)
{
    auto &s=*state;
    failed=!settings(false);
    ready=true;
    int64_t flush=ms()+300000,retry=0;
    bool parked=false,io_error=false,settings_error=failed.load();
    for (;;) {
        auto now=ms();
        if (changed.exchange(false)) {
            trace::Scope op({"track","settings","trk_options"});
            settings_error=!settings(true);
            if (settings_error) op.result=ESP_FAIL;
        }
        const bool exit=ending.load();
        unsigned n=s.in.load()-s.out.load();
        if (!exit && (flags&Record) && !s.points && now>=retry) {
            auto *p=static_cast<Point *>(heap_caps_calloc(capacity,sizeof(Point),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
            if (!writing.test_and_set()) {
                s.points=p;
                writing.clear();
                io_error=!p;
                if (!p) retry=now+5000;
            } else heap_caps_free(p);
        }
        if (!(flags&Record) && !n && s.points && !writing.test_and_set()) {
            if (s.in==s.out.load()) {
                heap_caps_free(s.points);
                s.points=nullptr;
            }
            writing.clear();
        }
        if (!s.parked) parked=false;
        if (n && (exit || (now>=retry && (now>=flush || n*sizeof(Point)>=32768 ||
                    (s.parked && !parked) || !(flags&Record))))) {
            io_error=!save(s,n);
            retry=now+(io_error?10000:0);
            if (!io_error) {
                parked=s.parked.load();
                flush=now+300000;
                if (s.in-s.out>0 && n>=batch) flush=now;
            }
        }
        queued=s.in-s.out;
        failed=io_error || settings_error;
        if (exit) {
            while (!io_error && s.in!=s.out.load()) io_error=!save(s,s.in-s.out);
            failed=io_error;
            history(s,true);
            network(s,true);
            break;
        }
        network(s,false);
        history(s,false);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    running=false;
    vTaskDeleteWithCaps(nullptr);
}
}
esp_err_t start(Resources &)
{
    trace::Scope op({"track","service","trk_start"});
    auto *mem=alloc<State>();
    if (!mem) { failed=true; op.result=ESP_ERR_NO_MEM; return ESP_OK; }
    state=new(mem) State{};
    paused=false; manual_sync=false; stopped=seen=last_time=0; cut=true;
    esp_fill_random(&state->session,sizeof(state->session));
    ready=false; ending=false; running=true;
    if (xTaskCreatePinnedToCoreWithCaps(worker,"trk_io",12288,nullptr,1,nullptr,1,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
        heap_caps_free(state->points);
        state->~State();
        heap_caps_free(state); state=nullptr;
        failed=true; running=false; op.result=ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
esp_err_t stop()
{
    trace::Scope op({"track","service","trk_stop"});
    ready=false;
    sensors::track_gps(false);
    ending=true;
    for (int i=0;i<600 && running;++i) vTaskDelay(pdMS_TO_TICKS(20));
    if (running) return op.result=ESP_ERR_TIMEOUT;
    if (state) {
        if (state->in!=state->out.load()) return op.result=ESP_FAIL;
        heap_caps_free(state->points);
        state->~State();
        heap_caps_free(state); state=nullptr;
    }
    return ESP_OK;
}
bool latest_fix(Point &out)
{
    if (writing.test_and_set()) return false;
    out=state->latest;
    writing.clear();
    return out.utc!=0;
}
void sample()
{
    if (!ready || !state) return;
    if (!(flags&Record)) { sensors::track_gps(false); cut=true; stopped=0; state->parked=false; paused=false; return; }
    if (writing.test_and_set()) return;
    Producer producer;
    if (!state->points) {cut=true;return;}
    if (!sensors::track_gps(true)) { cut=true; return; }
    using namespace sensors;
    auto &s=*state;
    Snapshot g{},p{};
    auto now=ms();
    int64_t segment{};
    auto fix=navigation(g,segment);
    if (g.state!=sensors::State::Valid || fix.state<3 || fix.state>5 ||
        (g.valid&(Latitude|Longitude))!=(Latitude|Longitude)) {cut=true;return;}
    if (g.sample_ms<=seen) return;
    if (segment>seen || g.sample_ms-seen>3000) { cut=true; stopped=0; }
    seen=g.sample_ms;
    timeval tv{};
    gettimeofday(&tv,nullptr);
    int64_t utc=int64_t(tv.tv_sec)*1000+tv.tv_usec/1000-(now-g.sample_ms);
    if (utc<1577836800000LL) {cut=true;return;}
    const auto &v=g.values;
    const bool slow=(g.valid&Speed) && v.speed_mps==0;
    if (paused && !(g.valid&Speed)) return;
    if (!slow) stopped=0;
    else if (!stopped) stopped=now;
    s.parked=stopped && now-stopped>=180000;
    const bool stop_edge=stopped && now-stopped>=10000;
    if (paused && slow) return;
    if (!slow) paused=false;
    auto &fixpoint=s.latest;
    fixpoint.utc=utc;
    fixpoint.lat=v.latitude_e7;fixpoint.lon=v.longitude_e7;
    fixpoint.valid=g.valid;
    fixpoint.alt=v.altitude_m;fixpoint.course=v.course_deg;fixpoint.speed=v.speed_mps;
    fixpoint.sats=v.satellites;
    if (read(pressure,now,p) && p.state==sensors::State::Valid && (p.valid&Pascals)) {
        fixpoint.valid|=Pascals;fixpoint.pressure=p.values.pressure_pa;
    }
    if (!stop_edge && !cut && slow && utc>=last_time && utc-last_time<60000 &&
        std::abs(int64_t(lat)-v.latitude_e7)<700 && std::abs(int64_t(lon)-v.longitude_e7)<700) return;
    unsigned i=s.in;
    if (i-s.out>=capacity) {
        cut=true; lost_count=++s.lost;
        trace::point({"track","gps","trk_gap"},esp_timer_get_time(),0,ESP_ERR_NO_MEM,int(s.lost));
        return;
    }
    if (!i) s.start=utc;
    auto &r=s.points[i%capacity];
    r=fixpoint;
    r.utc=utc; r.id=i+1; r.elapsed=uint32_t(now);
    r.lat=lat=v.latitude_e7; r.lon=lon=v.longitude_e7;
    r.cut=cut || utc<=last_time || utc-last_time>65000;
    last_time=utc;
    cut=false;
    s.in=i+1;
    if (stop_edge) paused=true;
    trace::point({"track","gps","trk_point"},esp_timer_get_time(),0,ESP_OK,int(i+1-s.out));
}
Status status()
{
    unsigned f=flags;
    return {bool(f&Record),bool(f&Upload),bool(f&Show),configured,online,live,busy,failed || gap,
            days,color,width,queued,lost_count,checked,missing,repaired,last,paused};
}
void command(Action a)
{
    trace::Scope op({"track","settings","trk_action"});
    switch(a) {
    case Action::Record: flags.fetch_xor(Record); break;
    case Action::Upload: flags.fetch_xor(Upload); break;
    case Action::Show: flags.fetch_xor(Show); break;
    case Action::Days: days=days==1?3:days==3?7:days==7?30:1; break;
    case Action::Color: color=(color+1)%3; break;
    case Action::Width: width=width>=7?3:width+2; break;
    case Action::Reload: manual_sync=true; reload=true; return;
    case Action::Sync: manual_sync=true; sync_now=true; return;
    }
    changed=true;
    invalidate_history();
    ++revision;
}
}
