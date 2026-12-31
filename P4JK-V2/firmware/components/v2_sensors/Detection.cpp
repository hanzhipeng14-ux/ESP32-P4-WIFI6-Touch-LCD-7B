#include "Detection.hpp"
#include "Battery.hpp"
#include "nvs_flash.h"
#include "nvs.h"
#include "GPS.hpp"
#include "navigation.hpp"
#include "v2_clock.hpp"
#include "PinConfig.h"
#include "v2_trace.hpp"
#include "driver/uart.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <new>
#include <cmath>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <atomic>

namespace v2::sensors {
static bool ensure_worker(uint32_t parent);
namespace {
constexpr uart_port_t port=UART_NUM_1;
constexpr int rates[]={115200,9600,38400,57600,19200,230400,460800,921600};
int64_t now() { return esp_timer_get_time()/1000; }
portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
Detection *latest;
std::atomic<bool> running{}, wanted{};
// Only the worker touches these handles. Keep failed cleanup retryable.
Battery meter;
std::atomic<bool> watching{};
Gauge reading{};
float charge=-1;
// Positive shunt current assumed from battery to load. Verify polarity on board.
constexpr int discharge_sign=1;
float estimate(float volts)
{
    constexpr float curve[]={3.20f,3.55f,3.65f,3.70f,3.74f,3.78f,3.82f,3.88f,3.96f,4.08f,4.20f};
    if (volts<=curve[0]) return 0;
    for (int i=1;i<=10;++i) if (volts<=curve[i])
        return 10*(i-1)+10*(volts-curve[i-1])/(curve[i]-curve[i-1]);
    return 100;
}
void integrate(const Values &v,int64_t ms)
{
    Gauge next{};
    if (v.volts>=2.5f && v.volts<=4.35f && std::isfinite(v.amps)) {
        const float a=v.amps*discharge_sign;
        const float voltage_soc=estimate(v.volts);
        const auto elapsed=ms-reading.stamp;
        if (charge<0 || !reading.stamp || elapsed>60000) charge=voltage_soc;
        else if (elapsed>0 && elapsed<=3000) {
            charge-=a*float(elapsed)/(2.55f*36000.f);
            if (std::abs(a)<0.03f) charge+=(voltage_soc-charge)*float(elapsed)/120000.f;
        }
        charge=std::fmax(0.f,std::fmin(100.f,charge));
        next={int(charge+0.5f),int(std::lround(v.volts*1000)),int(std::lround(a*1000)),ms};
    }
    portENTER_CRITICAL(&mux);
    reading=next;
    portEXIT_CRITICAL(&mux);
}
bool installed;
std::atomic<bool> gps_only{true},recording{};

esp_err_t start_uart(int baud)
{
    if (installed || uart_is_driver_installed(port)) return ESP_ERR_INVALID_STATE;
    uart_config_t cfg{};
    cfg.baud_rate=baud;
    cfg.data_bits=UART_DATA_8_BITS;
    cfg.parity=UART_PARITY_DISABLE;
    cfg.stop_bits=UART_STOP_BITS_1;
    cfg.flow_ctrl=UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk=UART_SCLK_DEFAULT;
    auto e=uart_driver_install(port,4096,0,0,nullptr,0);
    if (e!=ESP_OK) return e;
    installed=true;
    e=uart_param_config(port,&cfg);
    if (e==ESP_OK) e=uart_set_pin(port,UART_PIN_NO_CHANGE,pins::gps_rx,
                                   UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE);
    return e;
}

esp_err_t cleanup()
{
    auto result=meter.close();
    if (installed) {
        const auto e=uart_driver_delete(port);
        if (e==ESP_OK) installed=false;
        else result=e;
    }
    return result;
}

Position location;
Snapshot filtered{};
int64_t segment_start{};
bool valid(Coordinates p)
{
    return p.lon>=-1800000000 && p.lon<=1800000000 && p.lat>=-900000000 && p.lat<=900000000;
}
bool persist(Coordinates &point,bool write,uint32_t parent)
{
    trace::Scope t({"system","gps",write?"gps_save":"gps_restore"},parent);
    nvs_handle_t h{};
    t.result=nvs_flash_init();
    if (!t.result) t.result=nvs_open("v2_map",write?NVS_READWRITE:NVS_READONLY,&h);
    if (!t.result) {
        size_t size=sizeof point;
        if (write) {
            t.result=nvs_set_blob(h,"last_fix",&point,size);
            if (!t.result) t.result=nvs_commit(h);
        } else {
            t.result=nvs_get_blob(h,"last_fix",&point,&size);
            if (!t.result && (size!=sizeof point || !valid(point))) t.result=ESP_ERR_INVALID_RESPONSE;
        }
        nvs_close(h);
    }
    if (!write && t.result==ESP_ERR_NVS_NOT_FOUND) { t.result=ESP_OK; return false; }
    return !t.result;
}

void worker(void *context)
{
    auto session=trace::begin({"system","sensors","sensor_session"},uint32_t(reinterpret_cast<uintptr_t>(context)));
    const bool gps_session=wanted || recording;
    Navigation filter{};
    Position pos=position();
    if (gps_session && !pos.known) pos.known=persist(pos.last,false,session.id);
    Coordinates saved=pos.last;
    bool stored=pos.known;
    int64_t attempt=-60000;
    Detection d{};
    Binding bat{},nav{};
    GPS parser{};
    unsigned rate=0;
    bool active=false;
    auto prior=cleanup();
    if (prior==ESP_OK) {
        if (watching || (wanted && !gps_only)) bind(battery,local[battery-1],bat);
        if (gps_session) bind(gps,local[gps-1],nav);
    }
    d.power_error=bat.generation?ESP_OK:ESP_ERR_INVALID_STATE;
    d.baud=rates[rate];
    d.gps_error=nav.generation?start_uart(d.baud):ESP_ERR_INVALID_STATE;
    active=d.gps_error==ESP_OK;
    int64_t since=now(), last_frame=since, last_update=-1000;
    const auto started=since;
    auto save=[&]() {
        if (!pos.known || (stored && saved.lon==pos.last.lon && saved.lat==pos.last.lat)) return;
        attempt=now();
        if (persist(pos.last,true,session.id)) { saved=pos.last; stored=true; }
    };
    int previous=-1;
    uint8_t previous_lines=0;
    InaStage previous_stage=InaStage::None;
    int last_status=-1;
    unsigned seen=0, retry=0;
    while (wanted.load() || recording.load() || watching.load()) {
        if (gps_session!=bool(wanted || recording)) break;
        if ((watching || (wanted && !gps_only)) && !bat.generation) {
            bind(battery,local[battery-1],bat);
            retry=0;
        } else if (!watching && (!wanted || gps_only) && bat.generation) {
            stop(bat);
            bat={};
            meter.close();
            retry=0;
        }
        auto ms=now();
        if (due(bat,ms)) {
            Values v{};
            trace::Operation attempt{};
            if (retry) attempt=trace::begin({"system","sensors",retry==1?"ina_retry1":"ina_retry2"},session.id);
            const auto error=meter.sample(d,v);
            if (retry) trace::finish(attempt,error);
            else if (error!=ESP_OK) {
                trace::Scope first({"system","sensors","ina_first_fail"},session.id);
                first.result=error;
            }
            if (error==ESP_OK) {
                if (retry) ++d.recovered;
                retry=0;
                d.failed_cycles=0;
                d.power_error=ESP_OK;
                integrate(v,ms);
                publish(bat,ms,Volts|Amps|Watts,v);
            } else {
                ++d.failed_attempts;
                meter.invalidate();
                if (retry<2 && (error==ESP_ERR_NOT_FOUND || error==ESP_ERR_TIMEOUT)) {
                    ++retry;
                } else {
                    retry=0;
                    if (d.failed_cycles<2) ++d.failed_cycles;
                    d.power_error=error;
                    integrate(Values{},ms);
                    fail(bat,ms,State::Fault);
                }
            }
            if (!retry && (previous!=d.power_error || previous_lines!=d.lines || previous_stage!=d.stage)) {
                trace::Scope state({"system","sensors","ina_status"},session.id);
                state.result=previous=d.power_error;
                previous_lines=d.lines;
                previous_stage=d.stage;
                if (d.power_error!=ESP_OK) {
                    constexpr const char *level_names[]={"ina_both_low","ina_scl_low","ina_sda_low","ina_both_high"};
                    const char *reason=d.stage==InaStage::Identity ? "ina_id" :
                        d.stage==InaStage::Mode ? "ina_mode" :
                        d.power_error==ESP_ERR_NOT_FOUND ?
                            (d.stage==InaStage::Register ? "ina_reg_nack" : "ina_addr_nack") :
                        d.stage==InaStage::Pins ? "ina_pins" : "ina_timeout";
                    trace::Scope fault({"system","sensors",reason},state.id());
                    fault.result=d.power_error;
                    if (d.lines&4) {
                        trace::Scope pins_read({"system","sensors",level_names[d.lines&3]},state.id());
                        pins_read.result=d.power_error;
                    }
                }
            }
        }
        if (!gps_session) { vTaskDelay(pdMS_TO_TICKS(retry?10:100)); continue; }
        ms=now();
        if (active) {
            uint8_t bytes[256];
            bool change=false;
            for (int i=0;i<12;++i) {
                int n=uart_read_bytes(port,bytes,sizeof(bytes),0);
                if (n<0) { active=false; d.gps_error=ESP_FAIL; break; }
                if (!n) break;
                for (int j=0;j<n;++j) change|=parser.feed(char(bytes[j]),ms);
            }
            if (parser.frames!=seen) {
                last_frame=ms;
                seen=parser.frames;
                d.locked=true;
                d.gps_error=ESP_OK;
            }
            parser.expire(ms);
            if (parser.rmc_utc_us) {
                clock::gps(parser.rmc_utc_us);
                parser.rmc_utc_us=0;
            }
            if (change) {
                if (parser.valid) publish(nav,ms,parser.valid,parser.values);
                else fail(nav,ms,State::Waiting);
            }
            if (ms-last_frame>=4000 && d.locked) {
                d.locked=false;
                d.gps_error=ESP_ERR_TIMEOUT;
                fail(nav,ms,State::Offline);
            }
            if (!d.locked && ms-since>=2400) {
                since=ms;
                rate=(rate+1)%(sizeof(rates)/sizeof(*rates));
                d.baud=rates[rate];
                parser.n=0;
                auto e=uart_set_baudrate(port,d.baud);
                if (e==ESP_OK) e=uart_flush_input(port);
                if (e!=ESP_OK) { active=false; d.gps_error=e; }
                else if (!rate) { d.gps_error=ESP_ERR_TIMEOUT; fail(nav,ms,State::Offline); }
            }
        }
        const int link=d.locked ? 1 : -d.gps_error;
        if (link!=last_status || last_update<0) {
            trace::Scope status({"system","sensors","gps_link"},session.id);
            status.result=d.gps_error;
            last_status=link;
            if (!active && nav.generation) fail(nav,ms,State::Fault);
        }
        if (!retry && ms-last_update>=250) {
            last_update=ms;
            d.fix=parser.fix;
            d.frames=parser.frames;
            d.rejected=parser.rejected;
            d.now_ms=ms;
            read(battery,ms,d.power);
            read(gps,ms,d.position);
            pos.elapsed=ms-started;
            pos.used=(parser.valid&Satellites)?int(parser.values.satellites):-1;
            pos.visible=d.fix.gsv_ms?d.fix.visible:-1;
            Coordinates point{parser.values.longitude_e7,parser.values.latitude_e7};
            constexpr auto mask=Latitude|Longitude;
            const int old=pos.state;
            if (active && d.locked && d.fix.fixed && (parser.valid&mask)==mask && valid(point)) {
                pos.state=d.fix.gsa_ms && d.fix.dimension==3?5:d.fix.gsa_ms && d.fix.dimension==2?4:3;
                const auto old_suspect=filter.suspect;
                filter.update(d,point);
                if (filter.suspect && old_suspect!=filter.suspect) {
                    trace::Scope rejected({"map","gps","map_jump"},session.id);
                    rejected.result=ESP_ERR_INVALID_RESPONSE;
                }
                if (filter.good.sample_ms && ms-filter.good.sample_ms<3000) {
                    pos.known=true;
                    pos.last={filter.good.values.longitude_e7,filter.good.values.latitude_e7};
                } else pos.state=6;
                if (pos.state!=6 && pos.first<0) pos.first=pos.elapsed;
                if (ms-attempt>=60000) save();
            } else pos.state=!active?7:pos.first>=0?6:d.locked?2:1;
            if (pos.state!=old) {
                trace::Scope state({"system","gps","gps_status"},session.id);
                state.result=active?ESP_OK:d.gps_error;
            }
            portENTER_CRITICAL(&mux);
            location=pos;
            filtered=filter.good;
            segment_start=filter.segment;
            *latest=d;
            portEXIT_CRITICAL(&mux);
        }
        vTaskDelay(pdMS_TO_TICKS((active || retry)?10:100));
    }
    if (bat.generation) stop(bat);
    if (nav.generation) stop(nav);
    auto end=cleanup();
    if (pos.first>=0) save();
    portENTER_CRITICAL(&mux);
    auto *finished=latest;
    latest=nullptr;
    filtered={}; segment_start=0;
    location={};
    location.known=pos.known;
    location.last=pos.last;
    portEXIT_CRITICAL(&mux);
    finished->~Detection();
    heap_caps_free(finished);
    trace::finish(session,end);
    running.store(false);
    // An owner may have joined while the previous UART was shutting down.
    if (wanted || recording || watching) ensure_worker(0);
    vTaskDelete(nullptr);
}
}

Position navigation(Snapshot &out,int64_t &segment)
{
    portENTER_CRITICAL(&mux);
    auto result=location;
    out=filtered;
    segment=segment_start;
    portEXIT_CRITICAL(&mux);
    if (!out.sample_ms || now()-out.sample_ms>=3000) {
        out.state=State::Stale;
        if (result.state>=3 && result.state<=5) result.state=6;
    }
    return result;
}

Position position()
{
    portENTER_CRITICAL(&mux);
    auto result=location;
    portEXIT_CRITICAL(&mux);
    return result;
}

static bool ensure_worker(uint32_t parent)
{
    if (running.exchange(true)) return true;
    void *mem=heap_caps_malloc(sizeof(Detection),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (mem) {
        auto *fresh=new(mem) Detection{};
        portENTER_CRITICAL(&mux);
        latest=fresh;
        portEXIT_CRITICAL(&mux);
        if (xTaskCreatePinnedToCore(worker,"v2_detect",6144,reinterpret_cast<void *>(uintptr_t(parent)),2,nullptr,0)==pdPASS) return true;
        portENTER_CRITICAL(&mux);
        latest=nullptr;
        portEXIT_CRITICAL(&mux);
        fresh->~Detection();
        heap_caps_free(fresh);
    }
    running.store(false);
    return false;
}

bool detect_open(uint32_t parent,bool only_position)
{
    gps_only=only_position;
    wanted=true;
    if (ensure_worker(parent)) return true;
    wanted=false;
    return false;
}
bool watch_power(bool enable)
{
    watching=enable;
    return !enable || running.load() || ensure_worker(0);
}
Gauge gauge()
{
    portENTER_CRITICAL(&mux);
    auto value=reading;
    portEXIT_CRITICAL(&mux);
    if (now()-value.stamp>3000) value.percent=-1;
    return value;
}
bool track_gps(bool enable)
{
    recording=enable;
    return !enable || ensure_worker(0);
}
void detect_close() { wanted.store(false); }

void detect_read(Detection &out)
{
    portENTER_CRITICAL(&mux);
    if (latest) out=*latest;
    else out={};
    portEXIT_CRITICAL(&mux);
    const auto ms=now();
    if (ms-out.now_ms>=3000) { out={}; return; }
    out.now_ms=ms;
}
}
