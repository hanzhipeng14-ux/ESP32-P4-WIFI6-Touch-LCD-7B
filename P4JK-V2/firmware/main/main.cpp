#include "brookesia/lib_utils/log.hpp"
#include "esp_timer.h"
#include "esp_log.h"
#include "v2_diagnostics.hpp"
#include "v2_runtime.hpp"
#include "v2_wifi.hpp"
#include "v2_monitor.hpp"
#include "v2_cpu_guard.hpp"
#include "v2_clock.hpp"
#include "v2_storage.hpp"
#include "v2_file_server.hpp"
#include "v2_track.hpp"
#include "v2_rest.hpp"

namespace {
using namespace v2;
uint32_t sequence = 0;
void sample()
{
    v2::clock::tick();
    const auto start = esp_timer_get_time();
    if (++sequence == 0) ++sequence;
    Sample value{};
    value.sequence = sequence;
    value.uptime_us = start;
    cpu_guard::check(start);
    monitor::sample_status(value);
    value.memory = measure_memory();
    value.sample_us = esp_timer_get_time() - start;
    events().publish(value);
}

esp_err_t ready() { return ESP_OK; }
esp_err_t start_metrics(Resources &)
{
    sample();
    return ESP_OK;
}

Runtime runtime;
Module panel{"panel", start_panel, ready};
Module metrics{"memory", start_metrics, ready};
Module telemetry{"monitor", monitor::start, monitor::stop};
Module file_server{"files", files::start, files::stop};
Module rests{"rest",v2::rest::start,v2::rest::stop};
Module tracks{"tracks",track::start,track::stop};
Module tf{"storage", storage::start, storage::stop};
Module radio{"wifi", wifi::start, wifi::stop};
Module diagnostics{"diagnostics", start_page, pause_page};

esp_err_t boot()
{
    v2::clock::init();
    rests.tick=v2::rest::tick;
    rests.period_us=1000000;
    tracks.tick=track::sample;
    tracks.period_us=1000000;
    metrics.tick = sample;
    metrics.period_us = 1000000;
    monitor::bind(events());
    telemetry.tick = monitor::tick;
    telemetry.period_us = 1000000;
    auto err = events().bind();
    if (err == ESP_OK) err = runtime.add(panel);
    if (err == ESP_OK) err = runtime.add(metrics, &panel);
    if (err == ESP_OK) err = runtime.add(diagnostics, &metrics);
    if (err == ESP_OK) err = runtime.add(telemetry, &metrics);
    if (err == ESP_OK) err = runtime.add(radio, &diagnostics);
    if (err == ESP_OK) err = runtime.add(tf, &radio);
    if (err == ESP_OK) err = runtime.add(file_server, &tf);
    if (err == ESP_OK) err = runtime.add(tracks, &tf);
    if (err == ESP_OK) err = runtime.add(rests, &tf);
    return err == ESP_OK ? runtime.start() : err;
}
} // namespace

extern "C" void app_main()
{
    v2::monitor::watch_failures();
    v2::checkpoint(v2::Stage::App);
    BROOKESIA_LOGI("P4JK V2 baseline boot");
    const auto err = boot();
    if (err == ESP_OK) {
        // Reuse the main task rather than allocating another task stack.
        for (;;) {
            const auto deadline = runtime.dispatch(esp_timer_get_time());
            const auto remaining = deadline - esp_timer_get_time();
            const auto ms = remaining <= 0 ? 0 : remaining / 1000;
            const auto ticks = pdMS_TO_TICKS(ms > 1000 ? 1000 : ms);
            const auto flags = v2::events().wait(ticks ? ticks : 1);
            if (flags & v2::Events::Stop) break;
            if (flags & v2::Events::SampleNow) sample();
        }
    } else {
        ESP_LOGE("boot", "Startup failed: %s", esp_err_to_name(err));
    }
    v2::cpu_guard::stop();
    const auto cleanup = runtime.stop();
    if (cleanup != ESP_OK) ESP_LOGE("boot", "Cleanup incomplete: %s", esp_err_to_name(cleanup));
    // app_main may return; the event group and callback targets have static lifetime.
}
