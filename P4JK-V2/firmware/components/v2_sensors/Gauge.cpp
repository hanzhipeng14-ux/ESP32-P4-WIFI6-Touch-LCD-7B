#include "Detection.hpp"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <cmath>
#include <atomic>
#include "nvs_flash.h"
#include "nvs.h"

namespace v2::sensors {
namespace {
constexpr float design=2550.f;
struct Record {
    uint32_t version=1;
    float remaining=-1, capacity=design, zero_ma{};
    double discharged{};
    uint32_t learned{};
};
Record data;
std::atomic<int> request{};
int feedback{};
int64_t feedback_until{};
float zero_low{},zero_high{},zero_sum{};
unsigned zero_count{};
Gauge reading{};
portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
int64_t previous{}, quiet{};
float last_ma{}, average{};
float initial_v{};
unsigned initial_count{};
bool restored{},dirty{},storage_error{};
float saved{};
double saved_discharge{};
int64_t retry_at{},written{};
bool restore()
{
    nvs_handle_t handle{};
    auto err=nvs_flash_init();
    if (err!=ESP_OK) return false;
    err=nvs_open("v2_gauge",NVS_READONLY,&handle);
    if (err==ESP_ERR_NVS_NOT_FOUND) return true;
    if (err!=ESP_OK) return false;
    Record r{};
    size_t n=sizeof r;
    err=nvs_get_blob(handle,"state",&r,&n);
    nvs_close(handle);
    if (err==ESP_ERR_NVS_NOT_FOUND) return true;
    if (err!=ESP_OK || n!=sizeof r || r.version!=1 ||
        !(r.capacity>=design*0.2f && r.capacity<=design*1.15f) ||
        !(r.remaining>=0 && r.remaining<=r.capacity) ||
        !(std::abs(r.zero_ma)<=30) || !(r.discharged>=0 && r.discharged<1e9f)) return false;
    data=r;
    saved=r.remaining;
    saved_discharge=r.discharged;
    return true;
}
void checkpoint(int64_t ms)
{
    if (ms<retry_at) return;
    if (!dirty && (ms-written<60000 ||
        (std::abs(data.remaining-saved)<data.capacity*0.05f &&
         data.discharged-saved_discharge<design*0.05f))) return;
    nvs_handle_t handle{};
    auto err=nvs_open("v2_gauge",NVS_READWRITE,&handle);
    if (err==ESP_OK) {
        err=nvs_set_blob(handle,"state",&data,sizeof data);
        if (err==ESP_OK) err=nvs_commit(handle);
        nvs_close(handle);
    }
    storage_error=err!=ESP_OK;
    if (storage_error) { retry_at=ms+60000; dirty=true; return; }
    written=ms;
    saved=data.remaining;
    saved_discharge=data.discharged;
    dirty=false;
}
// Learn a usable discharge window, never infer health from voltage alone.
struct Window {
    int64_t taper{},low{},charging{};
    float delivered{};
    bool armed{},active{},started{};
};
Window window{};
void learn(float volts,float ma,float delta,int64_t ms)
{
    if (delta>0) data.discharged+=delta;
    if (ma<-100) {
        if (!window.charging) window.charging=ms;
        if (ms-window.charging>=30000) window.armed=true;
    } else window.charging=0;
    if (window.active && ma<-30 && (window.started || ma<-100)) {
        window.active=false;
        window.started=false;
        window.delivered=0;
        window.low=0;
    }
    if (ma>30) window.armed=false;
    if (window.armed && volts>=4.16f && ma>=-100 && ma<=30) {
        if (!window.taper) window.taper=ms;
        if (ms-window.taper>=180000) {
            window={};
            window.active=true;
            // Never force a large correction on plugging in.
            if (data.remaining>=0.99f*data.capacity) data.remaining=data.capacity;
            dirty=true;
        }
    } else window.taper=0;
    if (!window.active) return;
    if (!window.started && ma<=30) return;
    window.started=true;
    window.delivered+=delta;
    if (volts>3.40f || ma<=30 || ma>1275) { window.low=0; return; }
    if (!window.low) window.low=ms;
    if (ms-window.low<60000) return;
    const float measured=window.delivered;
    window={};
    if (measured<design*0.2f || measured>design*1.15f) return;
    const float fraction=data.remaining/data.capacity;
    data.capacity=data.learned?0.75f*data.capacity+0.25f*measured:measured;
    data.remaining=fraction*data.capacity;
    ++data.learned;
    dirty=true;
}
float estimate(float volts)
{
    constexpr float curve[]={3.20f,3.55f,3.65f,3.70f,3.74f,3.78f,3.82f,3.88f,3.96f,4.08f,4.20f};
    if (volts<=curve[0]) return 0;
    for (int i=1;i<=10;++i) if (volts<=curve[i])
        return 10*(i-1)+10*(volts-curve[i-1])/(curve[i]-curve[i-1]);
    return 100;
}

float limit(float v,float maximum)
{
    return std::fmax(0.f,std::fmin(maximum,v));
}
void publish(Gauge next)
{
    portENTER_CRITICAL(&lock);
    reading=next;
    portEXIT_CRITICAL(&lock);
}
}

bool calibrate(Calibration action,int percent)
{
    if (action==Calibration::None || percent<0 || percent>100) return false;
    int idle=0;
    return request.compare_exchange_strong(idle,int(action)*128+percent);
}

// Single writer in the INA226 worker. Positive current leaves the battery.
void integrate(const Values &v,int64_t ms)
{
    Gauge next{};
    const int code=request.exchange(0);
    const auto action=Calibration(code/128);
    if (code) { feedback=-1; feedback_until=ms+5000; }
    next.result=ms<feedback_until?feedback:0;
    if (!restored && action==Calibration::Defaults && nvs_flash_init()==ESP_OK &&
        v.volts>=2.5f && v.volts<=4.35f && std::isfinite(v.amps)) {
        restored=true;
        retry_at=0;
    }
    if (!restored) {
        if (ms<retry_at || !restore()) {
            if (ms>=retry_at) retry_at=ms+60000;
            next.save_error=true;
            publish(next);
            return;
        }
        restored=true;
    }
    next.save_error=storage_error;
    if (!(v.volts>=2.5f && v.volts<=4.35f && std::isfinite(v.amps))) {
        previous=quiet=0; zero_count=initial_count=0;
        window={};
        next.health=data.learned?int(std::lround(data.capacity*1000.f/design)):-1;
        next.full=data.learned?int(std::lround(data.capacity)):0;
        next.cycles10=int(std::lround(data.discharged*10/design));
        publish(next);
        return;
    }
    const float raw=v.amps*1000.f;
    if (!previous || ms-previous>3000 || std::abs(raw)>30) zero_count=0;
    if (std::abs(raw)<=30) {
        if (!zero_count || raw<zero_high-3 || raw>zero_low+3) {
            zero_low=zero_high=raw; zero_sum=0; zero_count=0;
        }
        zero_low=std::fmin(raw,zero_low);
        zero_high=std::fmax(raw,zero_high);
        if (zero_count<10) { zero_sum+=raw; ++zero_count; }
        else zero_sum=zero_sum*0.9f+raw;
    }
    if (code) {
        bool accepted=true;
        switch (action) {
        case Calibration::Full: data.remaining=data.capacity; break;
        case Calibration::Percent: data.remaining=data.capacity*(code%128)/100.f; break;
        case Calibration::Zero:
            if (zero_count>=5) data.zero_ma=zero_sum/zero_count;
            else accepted=false;
            break;
        case Calibration::Defaults: {
            const double discharged=data.discharged;
            data=Record{};
            data.discharged=discharged;
            break;
        }
        default: accepted=false;
        }
        if (accepted) {
            dirty=true; previous=quiet=0;
            feedback=1;
        } else feedback=-2;
        next.result=feedback;
    }
    next.zero=int(std::lround(data.zero_ma));
    const float ma=raw-data.zero_ma;
    const int64_t dt=previous && ms>previous && ms-previous<=3000?ms-previous:0;
    if (!dt) {
        quiet=0; average=0; window={};
        window.active=code && feedback==1 && action==Calibration::Full && v.volts>=4.10f;
    }
    if (data.remaining<0) {
        if (action!=Calibration::Defaults) {
            if (!initial_count || !dt || std::abs(initial_v-v.volts)>0.08f) {
                initial_v=v.volts;
                initial_count=0;
            }
            initial_v+=(v.volts-initial_v)/float(++initial_count);
            if (initial_count<5) {
                previous=ms;
                last_ma=ma;
                publish(next);
                return;
            }
        } else initial_v=v.volts;
        data.remaining=data.capacity*estimate(initial_v)/100.f;
        dirty=true;
    }
    const float delta=(last_ma+ma)*0.5f*float(dt)/3600000.f;
    data.remaining=limit(data.remaining-delta,data.capacity);
    if (dt) learn(v.volts,ma,delta,ms);
    next.learning=window.active;
    next.health=data.learned?int(std::lround(data.capacity*1000.f/design)):-1;
    next.full=data.learned?int(std::lround(data.capacity)):0;
    next.cycles10=int(std::lround(data.discharged*10/design));
    if (std::abs(ma)>30 || window.active || window.armed) quiet=0;
    else if (!quiet) quiet=ms;
    else if (ms-quiet>=180000 && dt) {
        const float target=data.capacity*estimate(v.volts)/100.f;
        const float step=data.capacity*float(dt)/6000000.f;
        data.remaining+=std::fmax(-step,std::fmin(step,target-data.remaining));
    }
    if (ma>30) average=average>0?average+(ma-average)*float(dt)/30000.f:ma;
    else average=0;
    previous=ms;
    last_ma=ma;
    checkpoint(ms);
    next.save_error=storage_error;
    next.percent=int(std::lround(100.f*data.remaining/data.capacity));
    next.remaining=int(std::lround(data.remaining));
    next.millivolts=int(std::lround(v.volts*1000));
    next.milliamps=int(std::lround(ma));
    next.stamp=ms;
    if (average>30) next.minutes=int(data.remaining*60.f/average);
    publish(next);
}

Gauge gauge()
{
    portENTER_CRITICAL(&lock);
    auto value=reading;
    portEXIT_CRITICAL(&lock);
    if (esp_timer_get_time()/1000-value.stamp>3000) value.percent=-1;
    return value;
}
}
