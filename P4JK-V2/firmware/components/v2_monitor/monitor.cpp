#include "v2_monitor.hpp"
#include "Detection.hpp"
#include "v2_diagnostics.hpp"
#include "v2_display_stats.hpp"
#include "v2_trace.hpp"
#include "road.hpp"
#include "v2_wifi.hpp"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cinttypes>

namespace v2::monitor {
namespace {
Events *source;
char device[13], boot[17];
uint32_t cursor;
unsigned mode, requested_stages, degraded;
int64_t heartbeat;
bool receiver, synced;
unsigned next_stage;
bool warming_up;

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

void change_mode(unsigned requested)
{
    if (mode == requested && !degraded) return;
    degraded = 0;
    if (requested == 0) {
        details(false);
        trace::enable(false);
        monitor_display(false);
        cursor = requested_stages = send_calls = send_us = 0;
        synced = false;
    } else {
        if (!mode) { monitor_display(true); warming_up = true; }
        if (!trace::enable(true)) degraded |= 1;
        if (!details(requested == 2)) degraded |= 2;
    }
    mode = requested;
}

// Fixed ASCII frame: @M1, mode, boot (16 hex), committed seq (8), missing stages (3), LF.
// A zero boot discovers a session but cannot acknowledge events from another boot.
void control(const char *p, int64_t now)
{
    if (memcmp(p, "@M1", 3) || p[3] < '0' || p[3] > '2') return;
    uint32_t ack = 0, mask = 0;
    for (unsigned i = 4; i < 31; ++i) {
        const char c = p[i];
        unsigned v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else return;
        if (i >= 28) mask = mask*16 + v;
        else if (i >= 20) ack = ack*16 + v;
    }
    const bool match = !memcmp(p+4, boot, 16);
    if (!match && memcmp(p+4, "0000000000000000", 16)) return;
    if (mask >= (1U << unsigned(Stage::Count)) || ack > trace::head()) return;
    heartbeat = now;
    change_mode(unsigned(p[3]-'0'));
    if (match && mode) {
        synced = true;
        cursor = ack;
        requested_stages = mask;
    }
}

void poll_control(int64_t now)
{
    static char frame[31];
    static unsigned used;
    char bytes[128];
    const auto n = read(STDIN_FILENO, bytes, sizeof(bytes));
    for (int i = 0; i < n; ++i) {
        const char c = bytes[i];
        if (c == '@') used = 0;
        if (c == '\n') {
            if (used == sizeof(frame)) control(frame, now);
            used = 0;
        } else if (used < sizeof(frame)) frame[used++] = c;
        else used = 0;
    }
    if (mode && now - heartbeat >= 5000000) change_mode(0);
}

void stage_record(char *line, size_t size)
{
    constexpr unsigned count = unsigned(Stage::Count);
    for (unsigned i = 0; i < count; ++i) {
        const unsigned index = next_stage++ % count;
        if (!(requested_stages & (1U << index))) continue;
        BootMemory r{};
        if (!boot_memory(Stage(index), r)) continue;
        const int n = snprintf(line, size,
            "{\"v\":1,\"type\":\"stage\",\"device\":\"%s\",\"boot\":\"%s\",\"stage\":%u,"
            "\"us\":%lld,\"used\":[%u,%u,%u],\"free\":[%u,%u,%u],\"largest\":[%u,%u,%u]}",
            device, boot, index, (long long)r.time_us,
            unsigned(r.used[0]), unsigned(r.used[1]), unsigned(r.used[2]),
            unsigned(r.free[0]), unsigned(r.free[1]), unsigned(r.free[2]),
            unsigned(r.largest[0]), unsigned(r.largest[1]), unsigned(r.largest[2]));
        if (n > 0 && size_t(n) < size) {
            if (emit(line)) requested_stages &= ~(1U << index);
        }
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
    // Use IDF's existing UART console FIFO. No driver task, DMA or RX ring.
    const int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    receiver = flags >= 0 && fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) == 0
               && uart_set_baudrate(UART_NUM_0, 921600) == ESP_OK;
    if (!receiver) ESP_LOGE("monitor", "UART control unavailable, monitoring disabled");
    return ESP_OK;
}

// Main-task only. Manual refreshes reuse the last reading instead of
// turning a short button interval into a new CPU measurement.
void sample_status(Sample &value)
{
    static int64_t last;
    static uint32_t idle[2];
    static int16_t cpu[2]{-1, -1};
    const auto now = value.uptime_us;
    if (receiver) poll_control(now);
    value.com_mode = uint8_t(mode);
    const auto span = now - last;
    if (!last || span >= 900000) {
        for (int core = 0; core < 2; ++core) {
            const uint32_t current = ulTaskGetIdleRunTimeCounterForCore(core);
            cpu[core] = -1;
            if (last && span < UINT32_MAX) {
                const auto elapsed = uint32_t(current - idle[core]);
                const int busy = 1000 - int(int64_t(elapsed) * 1000 / span);
                cpu[core] = int16_t(busy < 0 ? 0 : busy);
            }
            idle[core] = current;
        }
        last = now;
    }
    value.cpu[0] = cpu[0];
    value.cpu[1] = cpu[1];
}

void tick()
{
    static road::Row prior=road::previous();
    if (esp_timer_get_time() >= 30000000) checkpoint(Stage::Baseline);
    if (!mode) return;
    if (warming_up) { warming_up = false; return; }
    if (prior.version && synced && esp_reset_reason()!=ESP_RST_POWERON) {
        auto at=esp_timer_get_time();
        trace::point({"map","road","road_reset"},at,0,ESP_FAIL,int(esp_reset_reason()));
        trace::point({"map","road","road_cpu"},at,0,ESP_OK,(prior.cpu[0]+1)*1002+prior.cpu[1]+1);
        trace::point({"map","road","road_z"},at,0,ESP_OK,prior.zoom);
        trace::point({"map","road","road_dsi"},at,0,ESP_OK,prior.underruns);
        prior={};
    }
    // Report the preceding complete send cycle, including its sample line.
    const unsigned previous_calls = send_calls, previous_us = send_us;
    send_calls = send_us = 0;
    char line[896];
    if (synced) {
        const auto deadline=esp_timer_get_time()+80000;
        for (unsigned i = 0; i < 32; ++i) {
            if (i>=8 && esp_timer_get_time()>=deadline) break;
            if (!event_record(cursor, line, sizeof(line))) break;
        }
        if (requested_stages) stage_record(line, sizeof(line));
    }
    if (mode == 2 && !(degraded & 2)) {
        task_record(device, boot, line, sizeof(line));
        if (line[0]) emit(line);
        block_record(device, boot, line, sizeof(line));
        if (line[0]) emit(line);
    }
    auto s = source->read();
    auto radio = wifi::view(0);
    const auto &m = s.memory;
    const auto perf = display_stats();
    const auto gps=sensors::position();
    const auto *app = esp_app_get_description();
    char image[17];
    for (int i = 0; i < 8; ++i) snprintf(image + 2*i, 3, "%02x", unsigned(app->app_elf_sha256[i]));
    const int n = snprintf(line, sizeof(line),
        "{\"v\":1,\"type\":\"sample\",\"device\":\"%s\",\"boot\":\"%s\",\"firmware\":\"%s\","
        "\"image\":\"%s\",\"reset\":%u,\"seq\":%u,\"uptime\":%lld,\"rssi\":%d,\"cpu\":[%d,%d],"
        "\"ram\":[%zu,%zu,%zu],\"dma\":[%zu,%zu,%zu],\"psram\":[%zu,%zu,%zu],"
        "\"flash\":[%zu,%zu,%u],\"cursor\":%u,\"scene\":[%u,%u],"
        "\"gps\":[%d,%d,%d,%lld,%lld],"
        "\"display\":[%u,%u,%d,%u,%u,%u,%u,%u,%d],\"timing\":[%u,%u,%u,%u,%u,%u],\"monitor\":[%u,%u,%u]}",
        device, boot, app->version, image, unsigned(esp_reset_reason()), unsigned(s.sequence), (long long)s.uptime_us,
        radio.signal, int(s.cpu[0]), int(s.cpu[1]),
        m.internal.usage.used, m.internal.usage.total, m.internal.largest,
        m.internal_dma.usage.used, m.internal_dma.usage.total, m.internal_dma.largest,
        m.psram.usage.used, m.psram.usage.total, m.psram.largest,
        m.flash.app.used, m.flash.app.total, unsigned(m.flash.chip_bytes), unsigned(cursor),
        desktop_scene(), unsigned(radio.baseline),
        gps.state,gps.used,gps.visible,(long long)gps.elapsed,(long long)gps.first,
        unsigned(perf.elapsed_us), unsigned(perf.frames), int(perf.syncs), unsigned(perf.draw_us),
        unsigned(perf.flush_us), unsigned(perf.pixels), unsigned(perf.slow), unsigned(perf.bytes),
        int(perf.external), unsigned(perf.handlers), unsigned(perf.handler_us),
        unsigned(perf.touches), unsigned(perf.touch_us), previous_calls, previous_us,
        mode, degraded, unsigned(trace::unavailable_through()));
    if (n<=0 || size_t(n)>=sizeof(line)) {
        ESP_LOGE("monitor","Sample too long");
        return;
    }
    if (perf.map_seen) {
        static_assert(unsigned(MapPart::Count)==16);
        const auto *u=perf.map_us;
        const auto remaining=sizeof(line)-size_t(n-1);
        int added=snprintf(line+n-1,remaining,
            ",\"map_draw\":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]}",
            unsigned(u[0]),unsigned(u[1]),unsigned(u[2]),unsigned(u[3]),unsigned(u[4]),
            unsigned(u[5]),unsigned(u[6]),unsigned(u[7]),unsigned(u[8]),unsigned(u[9]),
            unsigned(u[10]),unsigned(u[11]),unsigned(u[12]),unsigned(u[13]),unsigned(u[14]),unsigned(u[15]));
        if (added<=0 || size_t(added)>=remaining) {
            ESP_LOGE("monitor","Map sample too long");
            return;
        }
    }
    emit(line);
}

esp_err_t stop() { change_mode(0); return ESP_OK; }
}
