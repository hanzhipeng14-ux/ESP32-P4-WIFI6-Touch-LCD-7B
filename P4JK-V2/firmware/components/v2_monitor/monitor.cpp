#include "v2_monitor.hpp"
#include "v2_display_stats.hpp"
#include "v2_trace.hpp"
#include "v2_wifi.hpp"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <cstdio>
#include <cstring>
#include <cinttypes>

namespace v2::monitor {
namespace {
Events *source;
char device[13], boot[17];
uint32_t cursor, replay;
unsigned next_stage;
int cpu[2]{-1,-1};

// One writer on the existing main task. Ordinary IDF log lines are ignored by the PC.
unsigned send_us, send_calls;
bool emit(const char *line)
{
    const auto start = esp_timer_get_time();
    const int n = printf("@P4JK %s\n", line);
    const auto status = fflush(stdout);
    send_us += unsigned(esp_timer_get_time() - start);
    ++send_calls;
    if (n < 0 || status != 0) {
        ESP_LOGE("monitor", "Console write failed");
        return false;
    }
    return true;
}

void stage_record(char *line, size_t size)
{
    constexpr unsigned count = unsigned(Stage::Count);
    for (unsigned i = 0; i < count; ++i) {
        const unsigned index = next_stage++ % count;
        BootMemory r{};
        if (!boot_memory(Stage(index), r)) continue;
        const int n = snprintf(line, size,
            "{\"v\":1,\"type\":\"stage\",\"device\":\"%s\",\"boot\":\"%s\",\"stage\":%u,"
            "\"us\":%lld,\"used\":[%u,%u,%u],\"free\":[%u,%u,%u],\"largest\":[%u,%u,%u]}",
            device, boot, index, (long long)r.time_us,
            unsigned(r.used[0]), unsigned(r.used[1]), unsigned(r.used[2]),
            unsigned(r.free[0]), unsigned(r.free[1]), unsigned(r.free[2]),
            unsigned(r.largest[0]), unsigned(r.largest[1]), unsigned(r.largest[2]));
        if (n > 0 && size_t(n) < size) emit(line);
        else ESP_LOGE("monitor", "Stage record too long");
        break;
    }
}

bool event_record(uint32_t &pos, char *line, size_t size)
{
    uint32_t seq = 0;
    auto err = trace::next(pos, line, size, seq);
    if (err == ESP_ERR_NOT_FOUND) return false;
    if (err != ESP_OK) {
        ESP_LOGE("monitor", "Trace encoding failed: %s", esp_err_to_name(err));
        return false;
    }
    line[strcspn(line, "\r\n")] = 0;
    if (!emit(line)) return false;
    pos = seq;
    return true;
}
}

void bind(Events &events) { source = &events; }

esp_err_t start(Resources &)
{
    if (!source) return ESP_ERR_INVALID_STATE;
    uint8_t mac[6]{};
    const auto err = esp_efuse_mac_get_default(mac);
    if (err != ESP_OK) return err;
    for (int i = 0; i < 6; ++i) snprintf(device + i*2, 3, "%02x", unsigned(mac[i]));
    snprintf(boot, sizeof(boot), "%016" PRIx64, trace::boot_id());
    return ESP_OK;
}

void tick()
{
    static int64_t last;
    static uint32_t idle[2];
    const auto now = esp_timer_get_time();
    for (int core = 0; core < 2; ++core) {
        uint32_t value = ulTaskGetIdleRunTimeCounterForCore(core);
        int64_t span = now - last;
        if (last && span > 0 && span < UINT32_MAX) {
            int busy = 1000 - int((int64_t(value - idle[core]) * 1000) / span);
            cpu[core] = busy < 0 ? 0 : busy > 1000 ? 1000 : busy;
        }
        idle[core] = value;
    }
    last = now;
    if (now >= 30000000) checkpoint(Stage::Baseline);
    // Report the preceding complete send cycle, including its sample line.
    const unsigned previous_calls = send_calls, previous_us = send_us;
    send_calls = send_us = 0;
    char line[896];
    // Bound console work. Replay buffered operations for late readers when idle.
    if (event_record(cursor, line, sizeof(line))) {
        event_record(cursor, line, sizeof(line));
    } else if (cursor) {
        if (replay >= cursor) replay = 0;
        event_record(replay, line, sizeof(line));
    }
    stage_record(line, sizeof(line));
    task_record(device, boot, line, sizeof(line));
    if (line[0]) emit(line);
    block_record(device, boot, line, sizeof(line));
    if (line[0]) emit(line);
    auto s = source->read();
    auto radio = wifi::view(0);
    const auto &m = s.memory;
    const auto perf = display_stats();
    const auto *app = esp_app_get_description();
    char image[17];
    for (int i = 0; i < 8; ++i) snprintf(image + 2*i, 3, "%02x", unsigned(app->app_elf_sha256[i]));
    const int n = snprintf(line, sizeof(line),
        "{\"v\":1,\"type\":\"sample\",\"device\":\"%s\",\"boot\":\"%s\",\"firmware\":\"%s\","
        "\"image\":\"%s\",\"seq\":%u,\"uptime\":%lld,\"rssi\":%d,\"cpu\":[%d,%d],"
        "\"ram\":[%zu,%zu,%zu],\"dma\":[%zu,%zu,%zu],\"psram\":[%zu,%zu,%zu],"
        "\"flash\":[%zu,%zu,%u],\"cursor\":%u,"
        "\"display\":[%u,%u,%d,%u,%u,%u,%u,%u,%d],\"timing\":[%u,%u,%u,%u,%u,%u]}",
        device, boot, app->version, image, unsigned(s.sequence), (long long)s.uptime_us,
        radio.signal, cpu[0], cpu[1],
        m.internal.usage.used, m.internal.usage.total, m.internal.largest,
        m.internal_dma.usage.used, m.internal_dma.usage.total, m.internal_dma.largest,
        m.psram.usage.used, m.psram.usage.total, m.psram.largest,
        m.flash.app.used, m.flash.app.total, unsigned(m.flash.chip_bytes), unsigned(cursor),
        unsigned(perf.elapsed_us), unsigned(perf.frames), int(perf.syncs), unsigned(perf.draw_us),
        unsigned(perf.flush_us), unsigned(perf.pixels), unsigned(perf.slow), unsigned(perf.bytes),
        int(perf.external), unsigned(perf.handlers), unsigned(perf.handler_us),
        unsigned(perf.touches), unsigned(perf.touch_us), previous_calls, previous_us);
    if (n > 0 && size_t(n) < sizeof(line)) emit(line);
    else ESP_LOGE("monitor", "Sample too long");
}

esp_err_t stop() { return ESP_OK; }
}
