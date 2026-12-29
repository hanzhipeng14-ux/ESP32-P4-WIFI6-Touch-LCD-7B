#include "v2_events.hpp"
#include "v2_wifi.hpp"
#include "v2_trace.hpp"
#include "v2_display_stats.hpp"
#include "lvgl.h"
#include <cstdio>
#include <atomic>
#include <cstring>

namespace v2 {
int display_hz_tenths() { return 604; }
Sample Events::read()
{
    Sample s{};
    s.uptime_us = int64_t(lv_tick_get())*1000;
    s.sequence = 1+lv_tick_get()/1000;
    s.com_mode = 1;
    s.cpu[0] = 30+(s.sequence*37)%450;
    s.cpu[1] = 2+(s.sequence*13)%120;
    s.memory.internal = {{612051,65912,546139,108},540000,458748};
    s.memory.internal_dma = {{573011,65912,507099,115},500000,458748};
    s.memory.psram = {{33481492,5828448,27653044,174},27000000,27262972};
    return s;
}
esp_err_t Events::request(uint32_t) { return ESP_OK; }
namespace trace {
Operation begin(Tag tag,uint32_t parent)
{
    static std::atomic<unsigned> serial{0};
    Operation op{};
    op.tag=tag;
    op.id=++serial;
    op.parent=parent;
    return op;
}
void finish(Operation &op,esp_err_t result,int32_t remaining)
{
    if (op.id) std::printf("%u %u %s %s %d %d\n",op.id,op.parent,op.tag.app,op.tag.name,result,remaining);
    op.id=0;
}
esp_err_t release_all(const char *,Resources &r,uint32_t) { return r.drain(); }
}
namespace wifi {
static bool manual,online,scanned;
static unsigned generation;
esp_err_t acquire(Demand &) { return ESP_OK; }
void release(Demand &) { if (!manual) online=false; }
esp_err_t set_manual(bool enabled) { manual=online=enabled; return ESP_OK; }
void close_list() { scanned=false; }
const char *security(uint8_t) { return "WPA2"; }
View view(unsigned)
{
    View v{};
    v.state=online ? "Online (sim)" : "Offline (sim)";
    v.scan_status=scanned ? "Ready" : "Idle";
    v.manual=manual;
    v.count=scanned;
    v.generation=generation;
    v.selected={"P4-SIM",-42,3};
    if (online) {
        std::strcpy(v.ip,"192.0.2.1");
        std::strcpy(v.connected,"P4-SIM");
        v.signal=-42;
    }
    return v;
}
bool request(Action a,const Network &,const char *,uint32_t)
{
    if (a==Action::scan) { scanned=true; ++generation; }
    else online=a==Action::join || a==Action::reconnect;
    return true;
}
}
}
