#include "wifi_page.hpp"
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
wifi::Network selected{};
const char *const map[] = {
    "Prev", "Next", "Scan", "\n",
    "1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n",
    "Clear", "0", "Del", "\n",
    "Connect", "Retry", "Drop", "\n", "Forget", "Back", ""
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
    if (first_scan && wifi::request(Action::scan)) first_scan = false;
    auto v = wifi::view(index_ap);
    if (generation != v.generation || index_ap >= v.count) {
        if (generation != v.generation) clear_digits();
        generation = v.generation;
        index_ap = 0;
        v = wifi::view(0);
    }
    selected = v.selected;
    if (v.count)
        lv_label_set_text_fmt(networks, "%u / %u    %s    %d dBm\n%s", index_ap + 1,
                              v.count, wifi::security(selected.auth), int(selected.signal), selected.name);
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
    if (!strcmp(text, "Back")) {
        close_wifi();
        return;
    }
    message("");
    if (!strcmp(text, "Scan")) {
        wifi::close_list();
        first_scan = true;
        index_ap = 0;
        clear_digits();
        refresh(nullptr);
        return;
    }
    if (!strcmp(text, "Next") || !strcmp(text, "Prev")) {
        const unsigned n = wifi::view(0).count;
        if (!n) return;
        index_ap = (index_ap + (text[0] == 'N' ? 1 : n - 1)) % n;
        clear_digits();
        refresh(nullptr);
        return;
    }
    const size_t n = strlen(digits);
    if (text[0] >= '0' && text[0] <= '9') {
        if (!selected.name[0]) return message("Select a network first");
        if (n == 64) return message("Maximum 64 digits");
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
            if (!selected.name[0]) return message("Select a network first");
            if (!strcmp(wifi::security(selected.auth), "Unsupported")) return message("Unsupported security");
            if (!selected.auth && n) return message("Open network - clear password");
            if (selected.auth && n < 8) return message("Enter at least 8 digits");
            if (n == 64 && !strcmp(wifi::security(selected.auth), "WPA3"))
                return message("WPA3 maximum 63 digits");
            action = Action::join;
        } else if (!strcmp(text, "Retry")) action = Action::reconnect;
        else if (!strcmp(text, "Drop")) action = Action::disconnect;
        else if (!strcmp(text, "Forget")) action = Action::forget;
        else return;
        if (!wifi::request(action, selected, digits)) return message("WiFi busy or unavailable");
        clear_digits();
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

void close_wifi()
{
    if (!panel) return;
    if (timer) lv_timer_delete(timer);
    timer = nullptr;
    clear_digits();
    wifi::close_list();
    lv_obj_delete(panel);
    panel = password = nullptr;
    selected = {};
}

void open_wifi(lv_event_t *)
{
    if (panel) return;
    panel = lv_obj_create(lv_screen_active());
    if (!panel) return;
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, 1024, 600);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x102333), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(panel, lv_color_hex(0xE5F2F4), 0);
    lv_obj_set_style_text_font(panel, &lv_font_montserrat_20, 0);
    networks = label(68, "");
    link = label(405, "");
    password = label(212, digits);
    notice = label(540, "");
    keys = lv_buttonmatrix_create(panel);
    if (!keys || !networks || !link || !password || !notice ||
        !label(20, "WiFi   /   networks by signal") || !label(172, "Password   /   digits") ||
        !label(360, "Connection")) {
        close_wifi();
        return;
    }
    lv_obj_set_pos(keys, 524, 14);
    lv_obj_set_style_text_font(keys, &lv_font_montserrat_20, LV_PART_ITEMS);
    lv_obj_set_size(keys, 484, 572);
    lv_buttonmatrix_set_map(keys, map);
    lv_buttonmatrix_set_button_ctrl_all(keys, LV_BUTTONMATRIX_CTRL_NO_REPEAT);
    index_ap = 0;
    first_scan = true;
    if (!lv_obj_add_event_cb(keys, key, LV_EVENT_VALUE_CHANGED, nullptr) ||
        !(timer = lv_timer_create(refresh, 500, nullptr))) {
        close_wifi();
        return;
    }
    refresh(nullptr);
}
}
