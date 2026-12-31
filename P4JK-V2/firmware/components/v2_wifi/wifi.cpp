#include "v2_wifi.hpp"
#include "v2_clock.hpp"
#include "v2_trace.hpp"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include "esp_heap_caps.h"

namespace v2::wifi {
namespace {
// UI never waits for SDIO, NVS or scan completion. Only copy small values under lock.
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
struct Guard {
    Guard() { portENTER_CRITICAL(&mux); }
    ~Guard() { portEXIT_CRITICAL(&mux); }
};
struct Profile {
    char name[33], digits[65];
    uint8_t auth;
};
struct Command {
    Action action;
    unsigned token;
    uint32_t parent;
    Profile profile;
};
Command pending{};
View info{};
Network *list = nullptr;
bool running, stopping, ready, enabled;
bool attempted, warmed;
esp_err_t shutdown_result = ESP_OK;
Demand manual;
// Coalesce switch changes on the existing internal-stack WiFi worker.
int pending_power = -1;
uint32_t power_parent;
bool power_failed;
unsigned network_users, map_users;
bool choose_map;
uint32_t session = 1;
unsigned users;
void invalidate_clients()
{
    choose_map = false;
    map_users = network_users = users = 0;
    if (!++session) ++session;
}
unsigned epoch;
esp_netif_t *netif;
bool initialized, started;
nvs_handle_t storage;
Profile saved{}, target{};
// Only publish identity under mux. Credentials stay on the WiFi worker.
constexpr unsigned limit = 8;
constexpr const char *keys[limit] = {"profile","profile1","profile2","profile3",
                                     "profile4","profile5","profile6","profile7"};
Network *known; // Worker stack, published only while ready.
unsigned slot_for(const char *name, uint8_t auth)
{
    if (known && name[0]) for (unsigned i=0;i<limit;++i)
        if (known[i].auth == auth && !strcmp(name,known[i].name)) return i;
    return limit;
}
unsigned vacancy()
{
    for (unsigned i=0;i<limit;++i) if (!known[i].name[0]) return i;
    return limit;
}
bool matches_saved(const Network &n)
{
    return slot_for(n.name,n.auth)!=limit;
}
bool want, trying, online, save_pending;
int64_t deadline, check_signal;
unsigned delay_s = 1;
constexpr unsigned max_retry_s = 5;
constexpr int64_t connect_timeout_us = 10000000;
constexpr int64_t online_check_us = 2000000, connecting_check_us = 500000;
esp_event_handler_instance_t disconnect_handler;
wifi_event_sta_disconnected_t disconnected{};
uint32_t origin;
trace::Operation attempt{};

// Preserve early boot events until the PC enables tracing. Only the worker drains.
struct Mark { int64_t at; const char *name; uint32_t parent; esp_err_t result; int32_t value; };
Mark phase_marks[12];
unsigned first, count;
uint32_t phase_parent;
int32_t dropped;
esp_event_handler_instance_t sta_watch, ip_watch;

void mark(const char *name, esp_err_t result = ESP_OK, int32_t value = -1)
{
    Guard guard;
    if (count == 12) {
        first = (first + 1) % 12;
        --count;
        if (dropped < INT32_MAX) ++dropped;
    }
    phase_marks[(first + count++) % 12] = {esp_timer_get_time(), name, phase_parent, result, value};
}

void publish_marks()
{
    for (unsigned i = 0; i < 12; ++i) {
        Guard guard;
        if (!count) return;
        const auto &m = phase_marks[first];
        if (dropped) {
            if (!trace::point({"wifi","radio","phase_lost"}, m.at, 0, ESP_FAIL, dropped)) return;
            dropped = 0;
        }
        if (!trace::point({"wifi","radio",m.name}, m.at, m.parent, m.result, m.value)) return;
        first = (first + 1) % 12;
        --count;
    }
}

void observe(void *, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT) {
        if (data && static_cast<ip_event_got_ip_t *>(data)->esp_netif == netif) mark("sta_ip");
    } else if (id == WIFI_EVENT_STA_START) mark("sta_start");
    else if (id == WIFI_EVENT_STA_CONNECTED) mark("sta_assoc");
    else if (id == WIFI_EVENT_STA_DISCONNECTED && data)
        mark("sta_leave", ESP_OK, static_cast<wifi_event_sta_disconnected_t *>(data)->reason);
}

esp_err_t local_leave()
{
    mark("sta_local");
    return esp_wifi_disconnect();
}

void wipe(Profile &p)
{
    volatile char *d = p.digits;
    for (size_t i = 0; i < sizeof(p.digits); ++i) d[i] = 0;
    p = {};
}

void state(const char *text)
{
    Guard guard;
    info.state = text;
    if (!online) {
        info.ip[0] = info.connected[0] = 0;
        info.signal = 0;
    }
}

bool supported(unsigned auth)
{
    return auth == WIFI_AUTH_OPEN || auth == WIFI_AUTH_WPA2_PSK ||
           auth == WIFI_AUTH_WPA_WPA2_PSK || auth == WIFI_AUTH_WPA3_PSK ||
           auth == WIFI_AUTH_WPA2_WPA3_PSK;
}

bool valid(const Profile &p)
{
    if (!p.name[0] || p.name[32] || p.digits[64] || !supported(p.auth)) return false;
    const size_t n = strlen(p.digits);
    if (p.auth == WIFI_AUTH_OPEN) return !n;
    return n >= 8 && n <= (p.auth == WIFI_AUTH_WPA3_PSK ? 63u : 64u) &&
           strspn(p.digits, "0123456789") == n;
}

bool read_slot(unsigned i, Profile &p)
{
    wipe(p);
    size_t size=sizeof p;
    if (storage && i<limit && nvs_get_blob(storage,keys[i],&p,&size)==ESP_OK &&
        size==sizeof p && valid(p)) return true;
    wipe(p);
    return false;
}

void catalog()
{
    uint8_t last=0;
    if (storage) nvs_get_u8(storage,"last_slot",&last);
    wipe(saved);
    for (unsigned i=0;i<limit;++i) {
        Profile p{};
        if (read_slot(i,p) && (i==last || !saved.name[0])) saved=p;
        {
            Guard guard;
            memcpy(known[i].name,p.name,sizeof p.name);
            known[i].auth=p.auth;
            known[i].signal=-127;
        }
        wipe(p);
    }
    Guard guard;
    info.profiles_full=vacancy()==limit;
}

struct Selection {
    uint8_t order[limit]{};
    unsigned count{}, cursor{};
    bool active{};
};
Selection selection;

void scan(unsigned token, uint32_t parent, bool automatic=false)
{
    trace::Scope event({"wifi", "radio", "scan"}, parent);
    if (!automatic) {
        Guard guard;
        if (token != epoch) { event.result = ESP_ERR_INVALID_STATE; return; }
        info.scan_status = "Scanning...";
    }
    uint16_t n = 0;
    auto err = esp_wifi_scan_start(nullptr, true);
    if (err == ESP_OK) err = esp_wifi_scan_get_ap_num(&n);
    Network *next = nullptr;
    unsigned used = 0;
    if (err == ESP_OK && n) {
        constexpr unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        auto *aps = static_cast<wifi_ap_record_t *>(heap_caps_calloc(n, sizeof(wifi_ap_record_t), caps));
        next = static_cast<Network *>(heap_caps_calloc(n+(automatic?0:limit), sizeof(Network), caps));
        if (!aps || !next) err = ESP_ERR_NO_MEM;
        // ESP-IDF returns records in descending RSSI order.
        else err = esp_wifi_scan_get_ap_records(&n, aps);
        for (unsigned i = 0; err == ESP_OK && i < n; ++i) {
            if (!aps[i].ssid[0]) continue;
            Network &item = next[used++];
            memcpy(item.name, aps[i].ssid, 32);
            item.signal = aps[i].rssi;
            item.auth = aps[i].authmode;
        }
        heap_caps_free(aps);
    }
    if (err != ESP_OK || !n) esp_wifi_clear_ap_list();
    unsigned seen=0, preferred=0;
    for (unsigned i=0;i<used;++i) {
        const unsigned slot=slot_for(next[i].name,next[i].auth);
        if (slot==limit || (seen & (1u<<slot))) continue;
        seen |= 1u<<slot;
        if (automatic) selection.order[selection.count++]=slot;
        else {
            const Network entry=next[i];
            if (preferred<i) memmove(next+preferred+1,next+preferred,(i-preferred)*sizeof(Network));
            next[preferred++]=entry;
        }
    }
    if (automatic) {
        heap_caps_free(next);
        event.result=err;
        return;
    }
    // Keep out-of-range profiles selectable for Forget.
    if (err==ESP_OK && !next && valid(saved)) {
        next=static_cast<Network *>(heap_caps_calloc(limit,sizeof(Network),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if (!next) err=ESP_ERR_NO_MEM;
    }
    if (err==ESP_OK && next) for (unsigned i=0;i<limit;++i)
        if (known[i].name[0] && !(seen & (1u<<i))) next[used++]=known[i];
    {
        Guard guard;
        if (token == epoch) {
            info.scan_status = err == ESP_OK ? (used ? "By signal" : "No networks") :
                               err == ESP_ERR_NO_MEM ? "Low memory" : "Scan failed - retry";
            if (err == ESP_OK && used) {
                list = next;
                next = nullptr;
                info.count = used;
            }
            ++info.generation;
        }
    }
    event.result = err;
    heap_caps_free(next);
}

// The event loop only posts a hint. The worker owns the connection and trace.
void on_disconnect(void *, esp_event_base_t, int32_t, void *data)
{
    if (!data) return;
    const auto &event = *static_cast<const wifi_event_sta_disconnected_t *>(data);
    if (event.ssid_len > sizeof(event.ssid) || !event.reason) return;
    Guard guard;
    if (!stopping) disconnected = event;
}

void clear_disconnect()
{
    Guard guard;
    disconnected = {};
}

void retry(const char *why)
{
    online = trying = false;
    deadline = esp_timer_get_time() + delay_s * 1000000LL;
    delay_s = delay_s * 2 < max_retry_s ? delay_s * 2 : max_retry_s;
    if (selection.active && selection.cursor<selection.count) deadline=0;
    state(why);
}

void connect_target()
{
    attempt = trace::begin({"wifi", "radio", "connect"}, origin);
    { Guard guard; phase_parent = attempt.id; }
    if (selection.active) mark("wifi_candidate",ESP_OK,selection.cursor);
    wifi_config_t cfg{};
    memcpy(cfg.sta.ssid, target.name, sizeof(cfg.sta.ssid));
    memcpy(cfg.sta.password, target.digits, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = static_cast<wifi_auth_mode_t>(target.auth);
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    cfg.sta.pmf_cfg.required = target.auth == WIFI_AUTH_WPA3_PSK;
    auto err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    volatile uint8_t *bytes = cfg.sta.password;
    for (size_t i = 0; i < sizeof(cfg.sta.password); ++i) bytes[i] = 0;
    clear_disconnect();
    if (err == ESP_OK) {
        mark("sta_call");
        err = esp_wifi_connect();
        mark("sta_return", err);
    } else mark("sta_config", err);
    if (err != ESP_OK) {
        trace::finish(attempt, err);
        retry("Connect failed - retrying");
        return;
    }
    trying = true;
    deadline = esp_timer_get_time() + connect_timeout_us;
    check_signal = 0;
    state("Connecting...");
}

void log_memory(const char *phase)
{
    const auto m = measure_memory();
    ESP_LOGI("v2_wifi", "%s free bytes: internal %zu, DMA subset %zu, PSRAM %zu",
             phase, m.internal.usage.free_bytes, m.internal_dma.usage.free_bytes,
             m.psram.usage.free_bytes);
}

bool map_needed()
{
    Guard guard;
    return map_users && !stopping && pending.action==Action::idle;
}

void choose_target()
{
    if (!map_needed()) {
        { Guard guard; if (map_users) return; }
        selection={};
        Guard guard;
        want=network_users && valid(saved) && !stopping;
        target=saved;
        return;
    }
    if (selection.cursor==selection.count) {
        selection.cursor=selection.count=0;
        trace::Scope pick({"wifi","radio","wifi_best"},origin);
        if (!valid(saved)) {
            pick.result=ESP_ERR_NOT_FOUND;
            selection={};
            want=false;
            state("No saved network");
            return;
        }
        state("Scanning...");
        scan(0,pick.id(),true);
        if (!selection.count) {
            pick.result=ESP_ERR_NOT_FOUND;
            retry("No saved network in range");
            return;
        }
    }
    if (!map_needed()) return;
    if (!read_slot(selection.order[selection.cursor++],target)) {
        retry("Saved network changed - rescan");
        return;
    }
    connect_target();
}

void poll_link()
{
    if (!want) return;
    const auto now = esp_timer_get_time();
    if (!online && !trying) {
        if (now >= deadline) {
            if (selection.active) choose_target();
            else connect_target();
        }
        return;
    }
    unsigned reason = 0;
    {
        Guard guard;
        if (disconnected.reason && disconnected.ssid_len == strlen(target.name) &&
            !memcmp(disconnected.ssid, target.name, disconnected.ssid_len))
            reason = disconnected.reason;
        disconnected = {};
    }
    if (!reason && now < check_signal && (online || now < deadline)) return;
    check_signal = now + (online ? online_check_us : connecting_check_us);
    wifi_ap_record_t ap{};
    esp_netif_ip_info_t addr{};
    const auto ap_status = esp_wifi_sta_get_ap_info(&ap);
    // Ignore deliberate leave events and late failures after association (DHCP pending).
    const bool failed = ap_status == ESP_ERR_WIFI_NOT_CONNECT &&
        (reason == WIFI_REASON_NO_AP_FOUND || reason == WIFI_REASON_AUTH_FAIL ||
         reason == WIFI_REASON_ASSOC_FAIL || reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
         reason == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ||
         reason == WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ||
         reason == WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD);
    // Same short-circuit order and RPC count as the original link check.
    const char *blocked = nullptr;
    auto status = ap_status;
    if (ap_status != ESP_OK) blocked = "sta_no_ap";
    else if (strncmp(reinterpret_cast<const char *>(ap.ssid), target.name, 32)) blocked = "sta_other";
    else if (!esp_netif_is_netif_up(netif)) blocked = "sta_down";
    else if ((status = esp_netif_get_ip_info(netif, &addr)) != ESP_OK) blocked = "sta_ip_err";
    else if (!addr.ip.addr) blocked = "sta_no_ip";
    if (blocked) {
        if (online || failed || now >= deadline) {
            mark(blocked, status == ESP_OK ? ESP_FAIL : status, reason);
            local_leave();
            if (online) {
                trace::Scope lost({"wifi", "radio", "link_lost"}, origin);
                lost.result = ESP_FAIL;
            } else trace::finish(attempt, failed ? ESP_ERR_WIFI_NOT_CONNECT : ESP_ERR_TIMEOUT);
            retry(online ? "Link lost - retrying" : "Check password / signal");
        }
        return;
    }
    const bool just_connected = !online;
    if (just_connected) {
        checkpoint(Stage::WifiOnline);
        trace::finish(attempt, ESP_OK);
        log_memory("got IP");
    }
    online = true;
    trying = false;
    delay_s = 1;
    if (just_connected) {
        selection={};
        unsigned slot=slot_for(target.name,target.auth);
        if (save_pending && slot==limit) slot=vacancy();
        if (save_pending || strcmp(target.name,saved.name) || target.auth!=saved.auth) {
            trace::Scope save({"wifi", "storage", "save_profile"}, origin);
            if (!storage || slot==limit) save.result=ESP_ERR_INVALID_STATE;
            else {
                if (save_pending) save.result=nvs_set_blob(storage,keys[slot],&target,sizeof target);
                if (save.result==ESP_OK) save.result=nvs_set_u8(storage,"last_slot",slot);
                if (save.result==ESP_OK) save.result=nvs_commit(storage);
                catalog();
            }
            save_pending=save_pending && save.result!=ESP_OK;
        }
    }
    char ip[16]{};
    snprintf(ip, sizeof(ip), IPSTR, IP2STR(&addr.ip));
    Guard guard;
    info.state = save_pending ? "Online - not saved" : "Online";
    memcpy(info.connected, target.name, sizeof(info.connected));
    info.signal = ap.rssi;
    memcpy(info.ip, ip, sizeof(ip));
}

void execute(const Command &cmd)
{
    if (cmd.action == Action::scan) {
        if (trying) {
            trace::finish(attempt, ESP_ERR_INVALID_STATE);
            local_leave();
            trying = false;
            deadline = 0;
        }
        scan(cmd.token, cmd.parent);
        return;
    }
    origin = cmd.parent;
    trace::Scope event({"wifi", "radio", cmd.action == Action::forget ? "forget" :
                        cmd.action == Action::disconnect ? "disconnect" :
                        cmd.action == Action::join ? "join" : "reconnect"}, origin);
    const unsigned slot=slot_for(cmd.profile.name,cmd.profile.auth);
    if (cmd.action==Action::forget) {
        if (slot==limit) { event.result=ESP_ERR_NOT_FOUND; state("No saved network"); return; }
        event.result=nvs_erase_key(storage,keys[slot]);
        if (event.result==ESP_OK) event.result=nvs_commit(storage);
        if (event.result!=ESP_OK) { state("Forget failed"); return; }
        catalog();
        if (selection.active) selection.count=selection.cursor=0;
        if (target.auth!=cmd.profile.auth || strcmp(target.name,cmd.profile.name)) {
            state("Forgotten");
            return;
        }
    }
    if (cmd.action==Action::join && slot==limit && vacancy()==limit) {
        event.result=ESP_ERR_NO_MEM;
        state("Profiles full");
        return;
    }
    Profile chosen{};
    if (cmd.action==Action::reconnect) {
        if (!cmd.profile.name[0]) chosen=saved;
        else read_slot(slot,chosen);
        if (!valid(chosen)) {
            event.result=ESP_ERR_NOT_FOUND;
            state("No saved network");
            return;
        }
    }
    selection={};
    trace::finish(attempt, ESP_ERR_INVALID_STATE);
    if (cmd.action == Action::join || cmd.action == Action::reconnect) {
        const bool switching = cmd.action == Action::join && valid(saved) &&
            (strcmp(cmd.profile.name, saved.name) || cmd.profile.auth != saved.auth);
        trace::point({"wifi","radio",switching ? "wifi_switch" :
                     cmd.action == Action::join ? "wifi_join" : "wifi_saved"},
                     esp_timer_get_time(), event.id(), ESP_OK, -1);
    }
    const auto disconnect_result = local_leave();
    want = trying = online = save_pending = false;
    wipe(target);
    if (cmd.action == Action::forget) {
        wifi_config_t blank{};
        event.result=esp_wifi_set_config(WIFI_IF_STA,&blank);
        state(event.result==ESP_OK ? "Forgotten" : "Saved removed; reset WiFi");
    } else if (cmd.action == Action::disconnect) {
        event.result = disconnect_result;
        state(disconnect_result == ESP_OK ? "Disconnected" : "Disconnect failed");
    }
    else {
        target = cmd.action == Action::join ? cmd.profile : chosen;
        wipe(chosen);
        if (!valid(target)) {
            event.result = ESP_ERR_NOT_FOUND;
            state("No saved network");
            return;
        }
        want = true;
        save_pending = cmd.action == Action::join;
        delay_s = 1;
        deadline = 0;
    }
}

bool restore_power()
{
    nvs_handle_t handle{};
    auto err = nvs_flash_init();
    if (err == ESP_OK) err = nvs_open("v2_wifi", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND)
            ESP_LOGW("v2_wifi", "WiFi preference unavailable: %s", esp_err_to_name(err));
        return false;
    }
    uint8_t on = 0;
    err = nvs_get_u8(handle, "power", &on);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // Upgrade from profile-only firmware without writing a default.
        Profile profile{};
        size_t size = sizeof(profile);
        err = nvs_get_blob(handle, "profile", &profile, &size);
        on = err == ESP_OK && size == sizeof(profile) && valid(profile);
        wipe(profile);
    }
    nvs_close(handle);
    if ((err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) || on > 1)
        ESP_LOGW("v2_wifi", "Invalid WiFi preference; starting offline");
    return err == ESP_OK && on == 1;
}

void flush_power()
{
    int value;
    uint32_t parent;
    {
        Guard guard;
        if (pending_power < 0) return;
        value = pending_power;
        parent = power_parent;
        pending_power = -1;
    }
    if (value && !want && valid(saved)) {
        target=saved;
        want=true;
        deadline=0;
        origin=parent;
    }
    trace::Scope save({"wifi", "storage", "save_power"}, parent);
    save.result = storage ? nvs_set_u8(storage, "power", uint8_t(value)) : ESP_ERR_INVALID_STATE;
    if (save.result == ESP_OK) save.result = nvs_commit(storage);
    if (save.result != ESP_OK) ESP_LOGE("v2_wifi", "WiFi switch not saved: %s", esp_err_to_name(save.result));
    Guard guard;
    power_failed = save.result != ESP_OK;
}

esp_err_t init()
{
    if (nvs_flash_init() == ESP_OK &&
        nvs_open("v2_wifi", NVS_READWRITE, &storage) == ESP_OK) {
        catalog();
    }
    auto err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    // Hosted stays up across WiFi sessions under its official constructor/destructor.
    netif = esp_netif_create_default_wifi_sta();
    if (!netif) return ESP_ERR_NO_MEM;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;
    err = esp_wifi_init(&cfg);
    mark("sta_init", err);
    if (err != ESP_OK) return err;
    initialized = true;
    if (!sta_watch) {
        err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, observe, nullptr, &sta_watch);
        if (err != ESP_OK) mark("sta_watch", err);
    }
    if (!ip_watch) {
        err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, observe, nullptr, &ip_watch);
        if (err != ESP_OK) mark("ip_watch", err);
    }
    if ((err = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK ||
        (err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return err;
    err = esp_wifi_start();
    mark("sta_ready", err);
    if (err != ESP_OK) return err;
    started = true;
    const auto registered = esp_event_handler_instance_register(
        WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_disconnect, nullptr, &disconnect_handler);
    if (registered != ESP_OK) {
        disconnect_handler = nullptr;
        ESP_LOGW("v2_wifi", "Disconnect events unavailable (%s), using polling", esp_err_to_name(registered));
    }
    return ESP_OK;
}

void worker(void *)
{
    auto boot = trace::begin({"wifi", "radio", "init"});
    { Guard guard; phase_parent = boot.id; }
    Network identities[limit]{};
    { Guard guard; known=identities; }
    selection={};
    const auto result = init();
    if (result == ESP_OK) checkpoint(Stage::WifiInit);
    trace::finish(boot, result);
    if (result == ESP_OK) {
        state(storage ? "WiFi ON" : "WiFi ON - no storage");
        target = saved;
        const bool has_profile = valid(target);
        {
            Guard guard;
            want = has_profile && network_users && !stopping;
            if (has_profile && !want) info.state = "WiFi OFF - Retry to connect";
            ready = !stopping;
        }
        if (want) trace::point({"wifi","radio","wifi_auto"}, esp_timer_get_time(),0,ESP_OK,-1);
        bool scan_only = has_profile && !want;
        for (;;) {
            flush_power();
            bool choose=false;
            Command cmd{};
            {
                Guard guard;
                if (stopping) break;
                if (scan_only && network_users && pending.action == Action::idle) {
                    want = true;
                    scan_only = false;
                }
                cmd = pending;
                if (cmd.action!=Action::scan) {
                    choose=choose_map && !online && cmd.action==Action::idle;
                    choose_map=false;
                }
                if (cmd.action == Action::join) wipe(pending.profile);
                pending.action = Action::idle;
            }
            if (cmd.action != Action::idle) {
                if (cmd.action != Action::scan) scan_only = false;
                execute(cmd);
            }
            if (cmd.action == Action::join) wipe(cmd.profile);
            {
                Guard guard;
                if (stopping) break;
            }
            if (choose) {
                scan_only=false;
                if (trying) {
                    local_leave();
                    trace::finish(attempt,ESP_ERR_INVALID_STATE);
                }
                trying=save_pending=false;
                selection={};
                selection.active=want=true;
                delay_s=1;
                origin=0;
                deadline=0;
                wipe(target);
            }
            poll_link();
            publish_marks();
            clock::network(online);
            vTaskDelay(pdMS_TO_TICKS(150));
        }
    } else {
        ESP_LOGE("v2_wifi", "Initialization failed: %s", esp_err_to_name(result));
        state("C6 init failed - offline");
    }
    {
        Guard guard;
        ready = false;
        stopping = true;
    }
    flush_power();
    auto off = trace::begin({"wifi", "radio", "power_down"});
    clock::network(false);
    close_list();
    trace::finish(attempt, ESP_ERR_INVALID_STATE);
    // No new commands or scan results can be published during teardown.
    esp_err_t cleanup = ESP_OK;
    if (sta_watch) {
        const auto rc = esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, sta_watch);
        if (rc == ESP_OK) sta_watch = nullptr;
        else mark("sta_watch", rc);
    }
    if (ip_watch) {
        const auto rc = esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_watch);
        if (rc == ESP_OK) ip_watch = nullptr;
        else mark("ip_watch", rc);
    }
    publish_marks();
    if (disconnect_handler) {
        cleanup = esp_event_handler_instance_unregister(
            WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, disconnect_handler);
        if (cleanup == ESP_OK) disconnect_handler = nullptr;
        else ESP_LOGE("v2_wifi", "Disconnect handler cleanup: %s", esp_err_to_name(cleanup));
    }
    clear_disconnect();
    if (started) {
        const auto stopped = esp_wifi_stop();
        if (stopped != ESP_OK) ESP_LOGW("v2_wifi", "Stop: %s", esp_err_to_name(stopped));
    }
    if (initialized) {
        const auto deinit = esp_wifi_deinit();
        if (deinit != ESP_OK) cleanup = deinit;
    }
    if (netif) esp_netif_destroy_default_wifi(netif);
    if (storage) nvs_close(storage);
    wipe(saved);
    wipe(target);
    trace::finish(off, cleanup);
    {
        Guard guard;
        known=nullptr;
        invalidate_clients();
        wipe(pending.profile);
        pending = {};
        info = {};
        info.state = cleanup != ESP_OK ? "WiFi stop failed - reset required" :
                     result == ESP_OK ? "WiFi OFF" : "WiFi init failed - retry";
        shutdown_result = cleanup;
        if (result == ESP_OK && cleanup == ESP_OK) warmed = true;
        if (cleanup != ESP_OK) enabled = false;
        stopping = running = false;
    }
    vTaskDelete(nullptr);
}
} // namespace

esp_err_t start(Resources &)
{
    {
        Guard guard;
        if (running || shutdown_result != ESP_OK) return ESP_ERR_INVALID_STATE;
        enabled = true;
        info.state = "WiFi OFF";
    }
    if (restore_power()) {
        trace::Scope boot({"wifi", "radio", "auto_on"});
        boot.result = acquire(manual);
        if (boot.result != ESP_OK) ESP_LOGW("v2_wifi", "Auto start failed; staying offline");
    }
    return ESP_OK;
}

esp_err_t acquire(Demand &client)
{
    {
        Guard guard;
        if (!enabled || stopping) return ESP_ERR_INVALID_STATE;
        if (client.session == session) return ESP_OK;
        client.session = session;
        ++users;
        if (client.mode_ != Demand::Mode::scan_only) ++network_users;
        if (client.mode_ == Demand::Mode::map) {
            ++map_users;
            if (!info.ip[0]) choose_map=true;
        }
        if (running) return ESP_OK;
        attempted = true;
        started = initialized = online = trying = save_pending = want = false;
        netif = nullptr;
        storage = 0;
        deadline = check_signal = 0;
        delay_s = 1;
        origin = 0;
        pending = {};
        info = {};
        info.state = "Starting C6...";
        running = true;
    }
    checkpoint(Stage::WifiBefore);
    // NVS writes need an internal stack. SDIO/RPC stacks are managed separately.
    if (xTaskCreate(worker, "v2_wifi", 6144, nullptr, 3, nullptr) != pdPASS) {
        Guard guard;
        invalidate_clients();
        stopping = running = false;
        info.state = "WiFi task unavailable";
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

// A transfer can finish after its owner leaves, but cannot start the radio.
bool hold_online(Demand &client)
{
    Guard guard;
    if (!enabled || !running || !ready || stopping || !info.ip[0] || !network_users ||
        client.mode_ != Demand::Mode::network || client.session == session) return false;
    client.session = session;
    ++users;
    ++network_users;
    return true;
}

void release(Demand &client)
{
    Guard guard;
    if (client.session != session) return;
    if (client.mode_ != Demand::Mode::scan_only) --network_users;
    if (client.mode_ == Demand::Mode::map && !--map_users) choose_map=false;
    client.session = 0;
    if (--users == 0) {
        stopping = true;
        ready = false;
        info.state = "Stopping WiFi...";
        info.ip[0] = 0;
    }
}

esp_err_t set_manual(bool on)
{
    trace::Scope event({"wifi", "radio", on ? "manual_on" : "manual_off"});
    if (on) event.result = acquire(manual);
    if (event.result == ESP_OK) {
        Guard guard;
        if (running && !stopping) {
            pending_power = on ? 1 : 0;
            power_parent = event.id();
        } else event.result = ESP_ERR_INVALID_STATE;
    }
    if (!on) release(manual);
    return event.result;
}

esp_err_t stop()
{
    {
        Guard guard;
        enabled = false;
        invalidate_clients();
        stopping = running;
        ready = false;
    }
    close_list();
    const auto until = esp_timer_get_time() + 15000000;
    for (;;) {
        {
            Guard guard;
            if (!running) return shutdown_result;
        }
        if (esp_timer_get_time() >= until) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

View view(unsigned index)
{
    Guard guard;
    View result = info;
    if (power_failed) result.state = "WiFi switch not saved";
    result.manual = manual.session == session;
    result.shared = users > unsigned(result.manual);
    // Only synchronized state is read here. An open settings page holds a shared demand.
    result.baseline = Baseline::busy;
    if (enabled && !stopping && !result.shared && pending.action == Action::idle) {
        if (!running && !attempted) result.baseline = Baseline::cold;
        else if (!running && warmed) result.baseline = Baseline::warm;
        else if (running && ready && result.manual && info.ip[0]) result.baseline = Baseline::connected;
    }
    if (index < info.count) {
        result.selected = list[index];
        result.saved_match = ready && matches_saved(result.selected);
    }
    return result;
}

const char *security(uint8_t auth)
{
    switch (auth) {
    case WIFI_AUTH_OPEN: return "Open";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/3";
    default: return "Unsupported";
    }
}

bool request(Action action, const Network &network, const char *digits, uint32_t parent)
{
    Command cmd{};
    cmd.action = action;
    cmd.parent = parent;
    if (action == Action::join) {
        if (strlen(digits) > 64) return false;
        memcpy(cmd.profile.name, network.name, sizeof(network.name));
        cmd.profile.auth = network.auth;
        strcpy(cmd.profile.digits, digits);
        if (!valid(cmd.profile)) {
            wipe(cmd.profile);
            return false;
        }
    }
    Guard guard;
    bool accepted = ready && !stopping && pending.action == Action::idle;
    if (action == Action::scan) {
        accepted = accepted && !list;
        cmd.token = epoch;
        if (accepted) info.scan_status = "Scan queued";
    }
    if ((action == Action::reconnect && network.name[0]) || action == Action::forget) {
        accepted = accepted && matches_saved(network);
        cmd.profile.auth = network.auth;
        memcpy(cmd.profile.name, network.name, sizeof network.name);
    }
    if (accepted) pending = cmd;
    wipe(cmd.profile);
    return accepted;
}

void close_list()
{
    Network *old;
    {
        Guard guard;
        old = list;
        list = nullptr;
        ++epoch;
        info.count = 0;
        info.scan_status = nullptr;
        if (pending.action == Action::scan) pending.action = Action::idle;
    }
    heap_caps_free(old);
}
}
