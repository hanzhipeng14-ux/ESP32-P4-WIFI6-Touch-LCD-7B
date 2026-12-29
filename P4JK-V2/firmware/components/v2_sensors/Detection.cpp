#include "Detection.hpp"
#include "Battery.hpp"
#include "GPS.hpp"
#include "v2_clock.hpp"
#include "PinConfig.h"
#include "v2_trace.hpp"
#include "driver/uart.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <new>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <atomic>

namespace v2::sensors {
namespace {
constexpr uart_port_t port=UART_NUM_1;
constexpr int rates[]={115200,9600,38400,57600,19200,230400,460800,921600};
int64_t now() { return esp_timer_get_time()/1000; }
portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
Detection *latest;
std::atomic<bool> running{}, wanted{};
// Only the worker touches these handles. Keep failed cleanup retryable.
Battery meter;
bool installed;
bool gps_only;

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

void worker(void *context)
{
    auto session=trace::begin({"system","sensors","sensor_session"},uint32_t(reinterpret_cast<uintptr_t>(context)));
    Detection d{};
    Binding bat{},nav{};
    GPS parser{};
    unsigned rate=0;
    bool active=false;
    auto prior=cleanup();
    if (prior==ESP_OK) {
        if (!gps_only) bind(battery,local[battery-1],bat);
        bind(gps,local[gps-1],nav);
    }
    d.power_error=bat.generation?ESP_OK:ESP_ERR_INVALID_STATE;
    d.baud=rates[rate];
    d.gps_error=nav.generation?start_uart(d.baud):ESP_ERR_INVALID_STATE;
    active=d.gps_error==ESP_OK;
    int64_t since=now(), last_frame=since, last_update=-1000;
    int previous=-1;
    uint8_t previous_lines=0;
    InaStage previous_stage=InaStage::None;
    int last_status=-1;
    unsigned seen=0, retry=0;
    while (wanted.load()) {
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
            portENTER_CRITICAL(&mux);
            *latest=d;
            portEXIT_CRITICAL(&mux);
        }
        vTaskDelay(pdMS_TO_TICKS((active || retry)?10:100));
    }
    if (bat.generation) stop(bat);
    if (nav.generation) stop(nav);
    auto end=cleanup();
    portENTER_CRITICAL(&mux);
    auto *finished=latest;
    latest=nullptr;
    portEXIT_CRITICAL(&mux);
    finished->~Detection();
    heap_caps_free(finished);
    trace::finish(session,end);
    running.store(false);
    vTaskDelete(nullptr);
}
}

bool detect_open(uint32_t parent,bool only_position)
{
    if (running.exchange(true)) return false;
    gps_only=only_position;
    wanted.store(true);
    void *mem=heap_caps_malloc(sizeof(Detection),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (mem) {
        latest=new(mem) Detection{};
        if (xTaskCreatePinnedToCore(worker,"v2_detect",6144,reinterpret_cast<void *>(uintptr_t(parent)),2,nullptr,0)==pdPASS) return true;
        latest->~Detection();
        heap_caps_free(latest);
        latest=nullptr;
    }
    wanted.store(false);
    running.store(false);
    return false;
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
