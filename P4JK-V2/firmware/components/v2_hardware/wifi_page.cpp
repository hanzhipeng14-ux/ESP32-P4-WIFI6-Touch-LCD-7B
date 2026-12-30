#ifndef P4_SIM
#include "v2_fonts.hpp"
#endif
#include "wifi_page.hpp"
#include "v2_statusbar.hpp"
#include "v2_trace.hpp"
#include "v2_wifi.hpp"
#include <cstdio>
#include <cstring>

namespace v2 {
namespace {
using wifi::Action;
lv_obj_t *panel, *networks, *link, *password, *notice, *keys;
lv_timer_t *timer;
char digits[65];
unsigned index_ap, generation;
bool first_scan;
unsigned reopen_ticks;
// Browsing networks alone must not override a persisted OFF switch.
wifi::Demand settings{wifi::Demand::Mode::scan_only};
uint32_t instance, scan_parent;
trace::Operation lifetime{};
Resources owner;
Lease panel_lease, timer_lease;
esp_err_t remove_panel(void *handle)
{
    lv_obj_delete(static_cast<lv_obj_t *>(handle));
    return ESP_OK;
}
esp_err_t remove_timer(void *handle)
{
    lv_timer_delete(static_cast<lv_timer_t *>(handle));
    return ESP_OK;
}
wifi::Network selected{};
bool saved_match{};
const char *const map[] = {
    "Prev", "Next", "Scan", "\n",
    "1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n",
    "Clear", "0", "Del", "\n",
    "Connect", "Retry", "Drop", "\n", "Forget", "Off", "Back", ""
};

void clear_digits()
{
    volatile char *p = digits;
    for (size_t i = 0; i < sizeof(digits); ++i) p[i] = 0;
    if (password) lv_label_set_text_static(password, digits);
}

void message(const char *text) { lv_label_set_text_static(notice, text); }

void refresh(lv_timer_t *)
{
    if (reopen_ticks) {
        const auto rc=wifi::acquire(settings);
        if (rc==ESP_OK) {
            reopen_ticks=0;
            first_scan=true;
            message("");
        } else {
            if (--reopen_ticks && rc==ESP_ERR_INVALID_STATE) return;
            reopen_ticks=0;
            message("WiFi unavailable - go back and retry");
            return;
        }
    }
    if (first_scan && wifi::request(Action::scan, {}, "", scan_parent)) first_scan = false;
    auto v = wifi::view(index_ap);
    if (generation != v.generation || index_ap >= v.count) {
        if (generation != v.generation) clear_digits();
        generation = v.generation;
        index_ap = 0;
        v = wifi::view(0);
    }
    selected = v.selected;
    saved_match = v.saved_match;
    if (v.count)
        lv_label_set_text_fmt(networks, "%u / %u    %s    %d dBm%s\n%s", index_ap + 1,
                              v.count, wifi::security(selected.auth), int(selected.signal), saved_match ? " [Saved]" : "", selected.name);
    else lv_label_set_text_static(networks, v.scan_status ? v.scan_status : "Waiting for WiFi");
    if (v.ip[0])
        lv_label_set_text_fmt(link, "%s   %d dBm\n%s\n%s", v.state, v.signal, v.connected, v.ip);
    else lv_label_set_text_static(link, v.state ? v.state : "Starting...");
}

void key(lv_event_t *)
{
    const auto id = lv_buttonmatrix_get_selected_button(keys);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
    const char *text = lv_buttonmatrix_get_button_text(keys, id);
    if (!text) return;
    // Never record a key ID, key label, network name or touch position.
    static const char *const actions[] = {
        "prev", "next", "rescan", "input", "input", "input",
        "input", "input", "input", "input", "input", "input",
        "clear", "input", "delete", "join", "retry", "drop", "forget", "wifi_off", "back"
    };
    if (id >= sizeof(actions) / sizeof(actions[0])) return;
    trace::Scope event({"wifi", "ui", actions[id]}, instance);
    const auto reject = [&](const char *reason) {
        event.result = ESP_ERR_INVALID_ARG;
        message(reason);
    };
    if (!strcmp(text, "Off")) {
        event.result = wifi::set_manual(false);
        if (event.result != ESP_OK) return message("WiFi busy - retry");
        event.result = close_wifi(event.id());
        return;
    }
    if (!strcmp(text, "Back")) {
        event.result = close_wifi(event.id());
        return;
    }
    message("");
    if (!strcmp(text, "Scan")) {
        wifi::close_list();
        first_scan = true;
        scan_parent = event.id();
        index_ap = 0;
        clear_digits();
        refresh(nullptr);
        return;
    }
    if (!strcmp(text, "Next") || !strcmp(text, "Prev")) {
        const unsigned n = wifi::view(0).count;
        if (!n) return reject("No networks");
        index_ap = (index_ap + (text[0] == 'N' ? 1 : n - 1)) % n;
        clear_digits();
        refresh(nullptr);
        return;
    }
    const size_t n = strlen(digits);
    if (text[0] >= '0' && text[0] <= '9') {
        if (!selected.name[0]) return reject("Select a network first");
        if (n == 64) return reject("Maximum 64 digits");
        digits[n] = text[0];
        digits[n + 1] = 0;
        lv_label_set_text_static(password, digits);
    } else if (!strcmp(text, "Del")) {
        if (n) digits[n - 1] = 0;
        lv_label_set_text_static(password, digits);
    } else if (!strcmp(text, "Clear")) {
        clear_digits();
    } else {
        Action action;
        if (!strcmp(text, "Connect")) {
            if (!selected.name[0]) return reject("Select a network first");
            if (!strcmp(wifi::security(selected.auth), "Unsupported")) return reject("Unsupported security");
            if (!selected.auth && n) return reject("Open network - clear password");
            if (selected.auth && !(saved_match && !n) && n < 8) return reject("Enter at least 8 digits");
            if (n == 64 && !strcmp(wifi::security(selected.auth), "WPA3"))
                return reject("WPA3 maximum 63 digits");
            action = saved_match && !n ? Action::reconnect : Action::join;
        } else if (!strcmp(text, "Retry")) action = Action::reconnect;
        else if (!strcmp(text, "Drop")) action = Action::disconnect;
        else if (!strcmp(text, "Forget")) action = Action::forget;
        else return;
        const bool retry_saved = !strcmp(text, "Retry");
        if (!wifi::request(action, retry_saved ? wifi::Network{} : selected, digits, event.id())) {
            event.result = ESP_ERR_INVALID_STATE;
            return message("WiFi busy or unavailable");
        }
        clear_digits();
        // An explicit Connect/Retry keeps the association after leaving settings.
        if (action == Action::join || action == Action::reconnect) {
            event.result = wifi::set_manual(true);
            if (event.result != ESP_OK) return message("Cannot keep WiFi on");
        }
        message("Request sent");
    }
}

lv_obj_t *label(int y, const char *text)
{
    auto *item = lv_label_create(panel);
    if (item) {
        lv_obj_set_pos(item, 24, y);
        lv_obj_set_width(item, 458);
        lv_label_set_long_mode(item, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text_static(item, text);
    }
    return item;
}
}

bool wifi_visible() { return panel != nullptr; }

esp_err_t close_wifi(uint32_t parent)
{
    if (!panel) return ESP_OK;
    trace::Scope close({"wifi", "page", "close"}, parent ? parent : instance);
    clear_digits();
    wifi::close_list();
    close.result = trace::release_all("wifi", owner, close.id());
    if (close.result != ESP_OK) {
        if (notice) message("Close failed - retry");
        return close.result;
    }
    timer = nullptr;
    panel = password = nullptr;
    selected = {};
    wifi::release(settings);
    trace::finish(lifetime, ESP_OK);
    return ESP_OK;
}

void open_wifi(lv_event_t *)
{
    trace::Scope open({"wifi", "page", "open"});
    if (panel) { open.result = ESP_ERR_INVALID_STATE; return; }
    instance = scan_parent = open.id();
    lifetime = trace::begin({"wifi", "page", "lifetime"}, instance);
    panel = lv_obj_create(lv_screen_active());
    if (!panel) { open.result = ESP_ERR_NO_MEM; trace::finish(lifetime, open.result); return; }
    open.result = owner.track(panel_lease, panel, remove_panel);
    if (open.result != ESP_OK) {
        lv_obj_delete(panel);
        panel = nullptr;
        trace::finish(lifetime, open.result);
        return;
    }
    lv_obj_remove_style_all(panel);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(panel, 0, statusbar::height);
    lv_obj_set_size(panel, 1024, statusbar::content_height);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x102333), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(panel, lv_color_hex(0xE5F2F4), 0);
    const lv_font_t *wifi_font=&lv_font_montserrat_20;
#ifndef P4_SIM
    wifi_font=fonts::face(fonts::Role::Wifi,wifi_font);
#endif
    lv_obj_set_style_text_font(panel, wifi_font, 0);
    networks = label(68, "");
    link = label(405, "");
    password = label(212, digits);
    notice = label(480, "");
    keys = lv_buttonmatrix_create(panel);
    if (!keys || !networks || !link || !password || !notice ||
        !label(20, "WiFi / [Saved] Connect without input") || !label(172, "Password   /   digits") ||
        !label(360, "Connection")) {
        open.result = ESP_ERR_NO_MEM;
        close_wifi();
        return;
    }
    lv_obj_set_pos(keys, 524, 14);
    lv_obj_set_style_text_font(keys, wifi_font, LV_PART_ITEMS);
    lv_obj_set_size(keys, 484, 492);
    lv_obj_add_flag(keys, LV_OBJ_FLAG_PRESS_LOCK);
    lv_buttonmatrix_set_map(keys, map);
    lv_buttonmatrix_set_button_ctrl_all(keys, LV_BUTTONMATRIX_CTRL_NO_REPEAT);
    index_ap = 0;
    first_scan = true;
    if (!lv_obj_add_event_cb(keys, key, LV_EVENT_VALUE_CHANGED, nullptr) ||
        !(timer = lv_timer_create(refresh, 500, nullptr))) {
        open.result = ESP_ERR_NO_MEM;
        close_wifi();
        return;
    }
    open.result = owner.track(timer_lease, timer, remove_timer);
    if (open.result != ESP_OK) {
        lv_timer_delete(timer);
        timer = nullptr;
        close_wifi();
        return;
    }
    reopen_ticks=0;
    open.result = wifi::acquire(settings);
    if (open.result != ESP_OK) {
        first_scan = false;
        if (open.result==ESP_ERR_INVALID_STATE) {
            reopen_ticks=10;
            message("Waiting for WiFi shutdown...");
            return;
        }
        message("WiFi unavailable - go back and retry");
    }
    refresh(nullptr);
}
}
