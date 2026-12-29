#include "v2_clock.hpp"
#include "v2_trace.hpp"
#include "esp_timer.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include <cstdlib>
#include <ctime>
#include <sys/time.h>

namespace v2::clock {
namespace {
constexpr int64_t second=1000000, hour=3600*second;
constexpr int64_t minimum=1704067200LL*second, maximum=4102444800LL*second;
struct Reading { int64_t utc, received; };
portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard() { portENTER_CRITICAL(&mux); }
    ~Guard() { portEXIT_CRITICAL(&mux); }
};
Reading satellite{}, internet{};
int64_t gps_after, network_after;
bool accepting, last_gps;
// WiFi worker only. No extra task, wait semaphore or persistent timer.
bool active;
int64_t deadline, retry;
unsigned server;
trace::Operation request{};
}

void init()
{
    // POSIX TZ uses the offset west of UTC. Keep epoch timestamps in UTC.
    if (setenv("TZ","CST-8",1)==0) tzset();
    else {
        trace::Scope error({"system","clock","clock_zone"});
        error.result=ESP_ERR_NO_MEM;
    }
}

void gps(int64_t utc_us)
{
    if (utc_us<minimum || utc_us>=maximum) return;
    const auto now=esp_timer_get_time();
    Guard lock;
    if (now>=gps_after) satellite={utc_us,now};
}

void receive_ntp(const timeval &tv)
{
    if (tv.tv_sec<minimum/second || tv.tv_sec>=maximum/second ||
        tv.tv_usec<0 || tv.tv_usec>=second) return;
    const auto now=esp_timer_get_time();
    Guard lock;
    if (accepting) internet={tv.tv_sec*second+tv.tv_usec,now};
}

void tick()
{
    Reading r{};
    bool from_gps=false;
    {
        Guard lock;
        from_gps=satellite.utc!=0;
        r=from_gps ? satellite : internet;
        satellite={};
        internet={};
    }
    if (!r.utc) return;
    const auto now=esp_timer_get_time();
    const auto age=now-r.received;
    if (age<0 || age>3*second) return;
    trace::Scope sync({"system","clock",from_gps?"gps_sync":"ntp_sync"});
    const auto adjusted=r.utc+age;
    timeval tv{};
    tv.tv_sec=adjusted/second;
    tv.tv_usec=adjusted%second;
    if (settimeofday(&tv,nullptr)!=0) { sync.result=ESP_FAIL; return; }
    Guard lock;
    last_gps=from_gps;
    if (from_gps) {
        gps_after=now+60*second;
        satellite={};
    }
    network_after=now+hour;
    accepting=false;
    internet={};
}

void network(bool online)
{
    const auto now=esp_timer_get_time();
    bool due, superseded;
    {
        Guard lock;
        due=now>=network_after;
        superseded=!due && last_gps;
        if (!online || !due || (active && now>=deadline)) {
            accepting=false;
            internet={};
        }
    }
    if (active && (!online || !due || now>=deadline)) {
        esp_netif_sntp_deinit();
        active=false;
        if (superseded) request.tag.name="ntp_superseded";
        trace::finish(request,!due ? ESP_OK : online ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_STATE);
        retry=now+60*second;
    }
    if (!online) { retry=0; return; }
    if (active || !due || now<retry) return;
    constexpr const char *hosts[]={"ntp.aliyun.com","pool.ntp.org"};
    {
        Guard lock;
        if (now<network_after || satellite.utc) return;
        accepting=true;
    }
    request=trace::begin({"system","clock","ntp_request"});
    esp_sntp_config_t cfg=ESP_NETIF_SNTP_DEFAULT_CONFIG(hosts[server++%2]);
    cfg.wait_for_sync=false;
    const auto result=esp_netif_sntp_init(&cfg);
    if (result==ESP_OK) {
        active=true;
        deadline=now+20*second;
    } else {
        trace::finish(request,result);
        retry=now+60*second;
        Guard lock;
        accepting=false;
    }
}
}

// ESP-IDF weak hook. Defer clock changes out of TCP/IP context so a late
// network response cannot overwrite a GPS correction.
extern "C" void sntp_sync_time(struct timeval *tv)
{
    if (tv) v2::clock::receive_ntp(*tv);
}
