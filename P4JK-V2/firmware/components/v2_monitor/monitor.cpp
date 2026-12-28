#include "v2_monitor.hpp"
#include "transport.h"
#include "v2_trace.hpp"
#include "v2_wifi.hpp"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"
#include "psa/crypto.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cinttypes>

namespace v2::monitor {
namespace {
Events *source;
std::atomic<bool> starting{}, active{}, advertised{};
std::atomic<int> cpu[2]{{-1}, {-1}};
int64_t next_start;
char device[13];
uint8_t fingerprint[32], paired[32], candidate[32];
bool has_peer;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
uint32_t pending;
int64_t expires;
bool allowed;

esp_err_t send_text(httpd_req_t *req, const char *text)
{
    httpd_ws_frame_t frame{};
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = reinterpret_cast<uint8_t *>(const_cast<char *>(text));
    frame.len = strlen(text);
    return httpd_ws_send_frame(req, &frame);
}

esp_err_t peer(bool save, uint8_t *digest)
{
    nvs_handle_t store;
    auto err = nvs_open("v2_monitor", save ? NVS_READWRITE : NVS_READONLY, &store);
    if (err != ESP_OK) return err;
    size_t len = 32;
    err = save ? nvs_set_blob(store, "peer", digest, len) : nvs_get_blob(store, "peer", digest, &len);
    if (err == ESP_OK && save) err = nvs_commit(store);
    nvs_close(store);
    return len == 32 ? err : ESP_ERR_INVALID_SIZE;
}

// This handler runs on the HTTPS task only. The UI can approve the displayed
// request but never touches a credential or performs a flash write.
esp_err_t handle(httpd_req_t *req)
{
    if (httpd_ws_get_fd_info(req->handle, httpd_req_to_sockfd(req)) != HTTPD_WS_CLIENT_WEBSOCKET) return ESP_FAIL;
    char in[112]{};
    httpd_ws_frame_t f{};
    if (httpd_ws_recv_frame(req, &f, 0) != ESP_OK || f.type != HTTPD_WS_TYPE_TEXT || !f.final ||
        f.len < 83 || f.len >= sizeof(in)) return ESP_FAIL;
    f.payload = reinterpret_cast<uint8_t *>(in);
    if (httpd_ws_recv_frame(req, &f, f.len) != ESP_OK || strlen(in) != f.len ||
        in[64] != ' ' || in[81] != ' ' || strspn(in, "0123456789abcdef") != 64 ||
        strspn(in + 65, "0123456789abcdef") != 16 ||
        strspn(in + 82, "0123456789") != f.len - 82 || f.len > 92) return ESP_FAIL;
    uint8_t material[96], digest[32];
    memcpy(material, fingerprint, 32);
    memcpy(material + 32, in, 64);
    size_t length = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, material, sizeof(material), digest, 32, &length) != PSA_SUCCESS)
        return ESP_FAIL;
    if (!has_peer || memcmp(digest, paired, 32)) {
        uint32_t code = (uint32_t(digest[0]) << 24) | (uint32_t(digest[1]) << 16) |
                        (uint32_t(digest[2]) << 8) | digest[3];
        code = code % 900000 + 100000;
        const auto now = esp_timer_get_time();
        portENTER_CRITICAL(&mux);
        if (!pending || now >= expires) {
            memcpy(candidate, digest, 32);
            pending = code;
            expires = now + 60000000;
            allowed = false;
        }
        const bool same = !memcmp(candidate, digest, 32);
        const bool accepted = allowed && same;
        if (accepted) pending = 0;
        portEXIT_CRITICAL(&mux);
        if (!same) return send_text(req, "BUSY");
        if (!accepted) return send_text(req, "PAIR");
        if (peer(true, digest) != ESP_OK) return send_text(req, "SAVE_FAILED");
        memcpy(paired, digest, 32);
        has_peer = true;
    }

    char boot[17];
    snprintf(boot, sizeof(boot), "%016" PRIx64, trace::boot_id());
    uint32_t cursor = 0;
    if (!memcmp(in + 65, boot, 16)) {
        const auto value = strtoull(in + 82, nullptr, 10);
        if (value > UINT32_MAX) return ESP_FAIL;
        cursor = uint32_t(value);
    }
    char line[896];
    for (int i = 0; i < 16; ++i) {
        uint32_t seq = 0;
        auto err = trace::next(cursor, line, sizeof(line), seq);
        if (err == ESP_ERR_NOT_FOUND) break;
        if (err != ESP_OK) return send_text(req, "TRACE_ERROR");
        if (send_text(req, line) != ESP_OK) return ESP_FAIL;
        cursor = seq;
    }
    auto s = source->read();
    auto radio = wifi::view(0);
    const auto &m = s.memory;
    const auto *app = esp_app_get_description();
    char image[17];
    for (int i = 0; i < 8; ++i) snprintf(image + 2*i, 3, "%02x", unsigned(app->app_elf_sha256[i]));
    const int n = snprintf(line, sizeof(line),
        "{\"v\":1,\"type\":\"sample\",\"device\":\"%s\",\"boot\":\"%s\",\"firmware\":\"%s\","
        "\"image\":\"%s\",\"seq\":%u,\"uptime\":%lld,\"rssi\":%d,\"cpu\":[%d,%d],"
        "\"ram\":[%zu,%zu,%zu],\"dma\":[%zu,%zu,%zu],\"psram\":[%zu,%zu,%zu],"
        "\"flash\":[%zu,%zu,%u],\"cursor\":%u}",
        device, boot, app->version, image, unsigned(s.sequence), (long long)s.uptime_us,
        radio.signal, cpu[0].load(), cpu[1].load(),
        m.internal.usage.used, m.internal.usage.total, m.internal.largest,
        m.internal_dma.usage.used, m.internal_dma.usage.total, m.internal_dma.largest,
        m.psram.usage.used, m.psram.usage.total, m.psram.largest,
        m.flash.app.used, m.flash.app.total, unsigned(m.flash.chip_bytes), unsigned(cursor));
    return n > 0 && size_t(n) < sizeof(line) ? send_text(req, line) : ESP_FAIL;
}

void launch(void *)
{
    uint8_t mac[6]{};
    auto err = esp_efuse_mac_get_default(mac);
    if (err == ESP_OK) {
        for (int i = 0; i < 6; ++i) snprintf(device + i*2, 3, "%02x", unsigned(mac[i]));
        has_peer = peer(false, paired) == ESP_OK;
        err = transport_start(handle, fingerprint);
    }
    if (err == ESP_OK) {
        active = true;
        char name[24];
        snprintf(name, sizeof(name), "p4jk-%s", device);
        if (mdns_init() == ESP_OK) {
            if (mdns_hostname_set(name) == ESP_OK &&
                mdns_service_add(name, "_p4jk", "_tcp", 8443, nullptr, 0) == ESP_OK)
                advertised = true;
            else mdns_free();
        }
    } else ESP_LOGE("monitor", "Start failed: %s", esp_err_to_name(err));
    starting = false;
    vTaskDelete(nullptr);
}
}

void bind(Events &events) { source = &events; }
esp_err_t start(Resources &) { return source ? ESP_OK : ESP_ERR_INVALID_STATE; }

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
    if (!starting && !active && now >= next_start && wifi::view(0).ip[0]) {
        next_start = now + 30000000;
        starting = true;
        if (xTaskCreate(launch, "mon_start", 12288, nullptr, 2, nullptr) != pdPASS) starting = false;
    }
}

uint32_t pending_code()
{
    const auto now = esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    const uint32_t code = !allowed && now < expires ? pending : 0;
    portEXIT_CRITICAL(&mux);
    return code;
}
bool approve(uint32_t code)
{
    const auto now = esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    allowed = code && code == pending && now < expires;
    const bool ok = allowed;
    portEXIT_CRITICAL(&mux);
    return ok;
}

const char *status()
{
    return !active ? (starting ? "Starting" : "Offline") : advertised ? "Ready" : "IP only";
}

esp_err_t stop()
{
    const auto until = esp_timer_get_time() + 10000000;
    while (starting) {
        if (esp_timer_get_time() >= until) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (advertised.exchange(false)) mdns_free();
    const auto err = transport_stop();
    if (err == ESP_OK) {
        active = false;
        portENTER_CRITICAL(&mux);
        pending = 0;
        allowed = false;
        portEXIT_CRITICAL(&mux);
    }
    return err;
}
}
