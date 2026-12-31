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
bool first_scan, off, turn_on;
unsigned scan_ticks;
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
    "Connect", "Retry", "Drop", "\n", "Forget", "On", "Off", "Back", ""
};

void clear_digits()
{
    volatile char *p = digits;
    for (size_t i = 0; i < sizeof(digits); ++i) p[i] = 0;
    if (password) lv_label_set_text_static(password, digits);
}

void message(const char *text) { lv_label_set_text_static(notice, text); }

const char *local(const char *cn, const char *en)
{
    lv_font_glyph_dsc_t glyph{};
    const auto *font = lv_obj_get_style_text_font(panel, LV_PART_MAIN);
    return lv_font_get_glyph_dsc(font, &glyph, 0x8fde, 0) && !glyph.is_placeholder ? cn : en;
}

const char *status_text(const char *s)
{
    if (!s) return local("正在启动", "Starting...");
    static const struct { const char *en, *cn; } messages[] = {
        {"Starting C6...", "正在启动无线模块"}, {"WiFi ON", "已开启，等待连接"},
        {"WiFi OFF - Retry to connect", "待连接，可选择已保存网络"},
        {"Connecting...", "正在连接"}, {"Online", "已连接"},
        {"Profiles full", "已存满8个，请先忘记一个"},
        {"No saved network in range", "附近没有已保存网络"},
        {"Online - not saved", "已连接，保存失败"},
        {"Check password / signal", "连接失败，检查密码或信号"},
        {"Connect failed - retrying", "连接失败，正在重试"},
        {"Link lost - retrying", "连接中断，正在重试"},
        {"Disconnected", "已断开"}, {"Disconnect failed", "断开失败"},
        {"No saved network", "没有已保存网络"}, {"Forgotten", "已忘记网络"},
        {"Saved network changed - rescan", "保存的网络已变更，请重新扫描"},
        {"WiFi OFF", "已关闭"}, {"Scanning...", "正在扫描"},
        {"Scan queued", "等待扫描"}, {"No networks", "未发现网络"},
        {"Scan failed - retry", "扫描失败，请重试"}, {"Low memory", "可用内存不足"},
        {"WiFi init failed - retry", "初始化失败，请重新扫描"},
        {"WiFi stop failed - reset required", "关闭失败，请重启"},
        {"WiFi switch not saved", "无线开关保存失败"},
        {"WiFi ON - no storage", "已开启，存储不可用"},
        {"WiFi task unavailable", "无线任务启动失败"},
        {"Forget failed", "忘记网络失败"}, {"Stopping WiFi...", "正在关闭"}
    };
    for (const auto &m : messages) if (!strcmp(s,m.en)) return local(m.cn,s);
    return s;
}

void refresh(lv_timer_t *)
{
    if (off) {
        const auto v = wifi::view(0);
        lv_label_set_text_static(networks, local("按 On 开启，或按 Scan 扫描", "On to enable / Scan to browse"));
        lv_label_set_text_static(link, v.shared ? local("其他服务正在使用 WiFi", "In use by another service") :
                                 status_text(v.state));
        return;
    }
    if (reopen_ticks) {
        const auto rc=wifi::acquire(settings);
        if (rc!=ESP_OK) {
            if (--reopen_ticks && rc==ESP_ERR_INVALID_STATE) return;
            reopen_ticks=0;
            off=true;
            turn_on=false;
            message(local("启动失败，请按 Scan 重试", "WiFi unavailable - tap Scan"));
            return;
        }
        reopen_ticks=0;
        message("");
    }
    if (first_scan) {
        if (wifi::request(Action::scan, {}, "", scan_parent)) {
            first_scan=false;
        } else if (scan_ticks && !--scan_ticks) {
            first_scan=turn_on=false;
            message(local("未能启动扫描，请重试", "Scan not started - retry"));
        }
    }
    if (turn_on && !first_scan) {
        turn_on=false;
        if (wifi::set_manual(true)!=ESP_OK)
            message(local("开启失败，请重试", "Cannot turn WiFi on"));
    }
    auto v = wifi::view(index_ap);
    if (generation != v.generation || index_ap >= v.count) {
        if (generation != v.generation) clear_digits();
        generation = v.generation;
        index_ap = 0;
        v = wifi::view(0);
    }
    selected = v.selected;
    saved_match = v.saved_match;
    if (v.count && selected.signal==-127)
        lv_label_set_text_fmt(networks,"%u / %u    %s    %s\n%s",index_ap+1,v.count,
                              wifi::security(selected.auth),saved_match ? local("已保存，未搜到","Saved, offline") : local("已忘记，请重扫","Forgotten, rescan"),selected.name);
    else if (v.count)
        lv_label_set_text_fmt(networks, "%u / %u    %s    %d dBm%s\n%s", index_ap + 1,
                              v.count, wifi::security(selected.auth), int(selected.signal), saved_match ? local(" [已保存]", " [Saved]") : "", selected.name);
    else lv_label_set_text_static(networks, v.scan_status ? status_text(v.scan_status) : local("等待扫描", "Waiting for WiFi"));
    if (v.ip[0])
        lv_label_set_text_fmt(link, "%s   %d dBm\n%s\n%s", status_text(v.state), v.signal, v.connected, v.ip);
    else lv_label_set_text_static(link, status_text(v.state));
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
        "clear", "input", "delete", "join", "retry", "drop", "forget", "wifi_on", "wifi_off", "back"
    };
    if (id >= sizeof(actions) / sizeof(actions[0])) return;
    trace::Scope event({"wifi", "ui", actions[id]}, instance);
    const auto reject = [&](const char *reason) {
        event.result = ESP_ERR_INVALID_ARG;
        message(reason);
    };
    if (!strcmp(text, "Back")) {
        event.result = close_wifi(event.id());
        return;
    }
    message("");
    if (!strcmp(text, "Off")) {
        if (!off) {
            event.result = wifi::set_manual(false);
            if (event.result != ESP_OK && wifi::view(0).manual)
                return message(local("关闭失败，请重试", "WiFi busy - retry"));
        }
        first_scan=turn_on=false;
        reopen_ticks=scan_ticks=0;
        off=true;
        wifi::close_list();
        wifi::release(settings);
        selected={};
        saved_match=false;
        clear_digits();
        refresh(nullptr);
        return;
    }
    if (!strcmp(text, "Scan") || !strcmp(text, "On")) {
        turn_on = !strcmp(text, "On");
        off=false;
        wifi::close_list();
        first_scan=true;
        reopen_ticks=10;
        scan_ticks=20;
        scan_parent=event.id();
        index_ap=0;
        selected={};
        saved_match=false;
        clear_digits();
        refresh(nullptr);
        return;
    }
    if (off || reopen_ticks) return reject(local("请先按 On 或 Scan", "Tap On or Scan first"));
    if (!strcmp(text, "Next") || !strcmp(text, "Prev")) {
        const unsigned n = wifi::view(0).count;
        if (!n) return reject(local("未发现网络", "No networks"));
        index_ap = (index_ap + (text[0] == 'N' ? 1 : n - 1)) % n;
        clear_digits();
        refresh(nullptr);
        return;
    }
    const size_t n = strlen(digits);
    if (text[0] >= '0' && text[0] <= '9') {
        if (!selected.name[0]) return reject(local("请先选择网络", "Select a network first"));
        if (n == 64) return reject(local("最多输入64位数字", "Maximum 64 digits"));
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
            if (!saved_match && wifi::view(index_ap).profiles_full)
                return reject(local("已存满8个，请先忘记一个","8 saved. Forget one first"));
            if (!selected.name[0]) return reject(local("请先选择网络", "Select a network first"));
            if (!strcmp(wifi::security(selected.auth), "Unsupported")) return reject(local("不支持此加密方式", "Unsupported security"));
            if (!selected.auth && n) return reject(local("开放网络请清空密码", "Open network - clear password"));
            if (selected.auth && !(saved_match && !n) && n < 8) return reject(local("新网络请输入至少8位数字", "Enter at least 8 digits"));
            if (n == 64 && !strcmp(wifi::security(selected.auth), "WPA3"))
                return reject(local("WPA3最多63位", "WPA3 maximum 63 digits"));
            action = saved_match && !n ? Action::reconnect : Action::join;
        } else if (!strcmp(text, "Retry")) action = Action::reconnect;
        else if (!strcmp(text, "Drop")) action = Action::disconnect;
        else if (!strcmp(text, "Forget")) {
            if (!saved_match) return reject(local("请选择已保存网络","Select a saved network"));
            action = Action::forget;
        }
        else return;
        const bool retry_saved = !strcmp(text, "Retry");
        if (!wifi::request(action, retry_saved ? wifi::Network{} : selected, digits, event.id())) {
            event.result = ESP_ERR_INVALID_STATE;
            return message(local("无线忙，请稍后重试", "WiFi busy or unavailable"));
        }
        clear_digits();
        // An explicit Connect/Retry keeps the association after leaving settings.
        if (action == Action::join || action == Action::reconnect) {
            event.result = wifi::set_manual(true);
            if (event.result != ESP_OK) return message(local("无法保持连接", "Cannot keep WiFi on"));
        }
        message(local("已提交请求", "Request sent"));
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
        if (notice) message(local("关闭失败，请重试", "Close failed - retry"));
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
    link = label(391, "");
    password = label(212, digits);
    notice = label(466, "");
    keys = lv_buttonmatrix_create(panel);
    if (!keys || !networks || !link || !password || !notice ||
        !label(20, local("已保存网络可直接按 Connect", "WiFi / [Saved] Connect without input")) || !label(172, local("密码 / 仅数字", "Password   /   digits")) ||
        !label(360, local("连接状态", "Connection"))) {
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
    off=turn_on=false;
    scan_ticks=20;
    reopen_ticks=0;
    open.result = wifi::acquire(settings);
    if (open.result != ESP_OK) {
        if (open.result==ESP_ERR_INVALID_STATE) {
            reopen_ticks=10;
            message(local("正在等待无线模块关闭", "Waiting for WiFi shutdown..."));
            return;
        }
        off=true;
        message(local("启动失败，请按 Scan 重试", "WiFi unavailable - tap Scan"));
    }
    refresh(nullptr);
}
}
