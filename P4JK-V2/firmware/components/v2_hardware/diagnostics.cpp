#include "v2_diagnostics.hpp"
#include "v2_wifi.hpp"
#include "wifi_page.hpp"
#include "bsp/esp32_p4_wifi6_touch_lcd_7b.h"
#include "bsp/display.h"
#include "lvgl.h"
#include "esp_lv_adapter.h"
#include "esp_log.h"
#include "esp_attr.h"
#include <cstdio>
#include <cstring>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "v2_display_stats.hpp"

namespace v2 {
void observe_display(lv_display_t *display);
namespace {
Events channel;
lv_display_t *display = nullptr;
lv_obj_t *page = nullptr;
struct Row {
    lv_obj_t *bar, *percent, *values, *detail;
    char percent_text[16], value_text[96], detail_text[80];
    unsigned last;
};
EXT_RAM_BSS_ATTR Row rows[5]{};
lv_obj_t *touch_info = nullptr, *dot = nullptr;
lv_indev_t *input = nullptr;
EXT_RAM_BSS_ATTR char touch_text[128];
struct TouchStats {
    unsigned reads, errors, presses;
    uint16_t x, y;
    bool seen, failed, hooked;
} touch{};
lv_obj_t *clock_label = nullptr;
lv_obj_t *cores[2]{}, *com_label = nullptr;
EXT_RAM_BSS_ATTR char core_text[2][20], com_text[16];
lv_obj_t *status = nullptr, *radio_status = nullptr;
EXT_RAM_BSS_ATTR char radio_text[72];
EXT_RAM_BSS_ATTR char clock_text[96], status_text[64];
lv_timer_t *refresh = nullptr;
Lease page_lease{}, timer_lease{};
bool attempted = false;
uint32_t rendered = 0;

class DisplayLock {
public:
    DisplayLock() : locked(bsp_display_lock(500)) {}
    ~DisplayLock() { if (locked) bsp_display_unlock(); }
    DisplayLock(const DisplayLock &) = delete;
    const bool locked;
};

// Mutable buffers have page lifetime. LVGL never receives a stack pointer.
template<size_t N, typename... Args>
void update(lv_obj_t *label, char (&buffer)[N], const char *format, Args... args)
{
    char next[N];
    const int n = std::snprintf(next, N, format, args...);
    if (n < 0 || static_cast<size_t>(n) >= N) {
        ESP_LOGE("page", "Label formatting failed or truncated");
        lv_label_set_text_static(label, "Format error");
        return;
    }
    if (lv_label_get_text(label) == buffer && std::strcmp(buffer, next) == 0) return;
    std::memcpy(buffer, next, size_t(n) + 1);
    lv_label_set_text_static(label, buffer);
}

lv_obj_t *label_at(int x, int y, const char *text)
{
    auto *label = lv_label_create(page);
    if (label) {
        lv_label_set_text_static(label, text);
        lv_obj_set_pos(label, x, y);
    }
    return label;
}

bool make_row(Row &r, int y, const char *name)
{
    r.last = 1001;
    if (!label_at(32, y, name)) return false;
    r.percent = label_at(0, 0, "--");
    r.values = label_at(32, y + 46, "");
    r.detail = label_at(0, 0, "");
    r.bar = lv_bar_create(page);
    if (!r.percent || !r.values || !r.detail || !r.bar) return false;
    lv_obj_align(r.percent, LV_ALIGN_TOP_RIGHT, -32, y);
    lv_obj_align(r.detail, LV_ALIGN_TOP_RIGHT, -32, y + 46);
    lv_obj_set_style_text_color(r.detail, lv_color_hex(0xB0C7D9), 0);
    lv_obj_set_pos(r.bar, 32, y + 29);
    lv_obj_set_size(r.bar, 960, 10);
    lv_bar_set_range(r.bar, 0, 1000);
    lv_obj_set_style_bg_color(r.bar, lv_color_hex(0x31475A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(r.bar, LV_OPA_COVER, LV_PART_MAIN);
    return true;
}

void gauge(Row &r, const Usage &u)
{
    const unsigned v = u.total ? u.tenths : 1002;
    if (v == r.last) return;
    r.last = v;
    const auto color = lv_color_hex(!u.total ? 0xB0C7D9 :
        v < 700 ? 0x50E1AC : v < 850 ? 0xFFE16A : v < 950 ? 0xFFA044 : 0xFF626D);
    lv_obj_set_style_text_color(r.percent, color, 0);
    lv_obj_set_style_bg_color(r.bar, color, LV_PART_INDICATOR);
    lv_bar_set_value(r.bar, u.total ? v : 0, LV_ANIM_OFF);
    if (u.total) update(r.percent, r.percent_text, "%u.%u%%", v / 10, v % 10);
    else lv_label_set_text_static(r.percent, "N/A");
}

void show_heap(Row &r, const HeapStats &h)
{
    const Usage &u = h.usage;
    gauge(r, u);
    if (!u.total) {
        lv_label_set_text_static(r.values, "Heap unavailable");
        lv_label_set_text_static(r.detail, "");
        return;
    }
    update(r.values, r.value_text, "Total %zu    Used %zu    Free %zu",
           u.total / 1024, u.used / 1024, u.free_bytes / 1024);
    update(r.detail, r.detail_text, "Min free %zu    Largest %zu",
           h.minimum / 1024, h.largest / 1024);
}

// Same read sequence as the official adapter. No extra bus polling or task.
esp_err_t read_touch(esp_lcd_touch_handle_t tp, esp_lcd_touch_point_data_t *points,
                     uint8_t *count, uint8_t capacity, void *)
{
    const auto start = monitoring_display() ? esp_timer_get_time() : 0;
    ++touch.reads;
    *count = 0;
    auto err = esp_lcd_touch_read_data(tp);
    if (err == ESP_OK) err = esp_lcd_touch_get_data(tp, points, count, capacity);
    if (start) record_touch(uint32_t(esp_timer_get_time() - start));
    touch.failed = err != ESP_OK;
    if (touch.failed) {
        *count = 0;
        if (++touch.errors == 1) ESP_LOGE("page", "GT911: %s", esp_err_to_name(err));
    } else if (*count && !wifi_visible()) {
        touch.seen = true;
        touch.x = points[0].x;
        touch.y = points[0].y;
    }
    return err;
}

void show_touch()
{
    const char *state = !input ? "NO INPUT" : !touch.hooked ? "NO PROBE" :
                        !touch.reads ? "WAIT" : touch.failed ? "ERROR" : "OK";
    if (touch.seen)
        update(touch_info, touch_text, "GT911 %s   Reads %u   Errors %u   XY %u,%u   LVGL taps %u",
               state, touch.reads, touch.errors, unsigned(touch.x), unsigned(touch.y), touch.presses);
    else
        update(touch_info, touch_text, "GT911 %s   Reads %u   Errors %u   XY --   LVGL taps %u",
               state, touch.reads, touch.errors, touch.presses);
}

void pressed(lv_event_t *)
{
    if (wifi_visible()) return;
    ++touch.presses;
    lv_point_t point{};
    lv_indev_get_point(input, &point);
    lv_obj_set_pos(dot, point.x - 8, point.y - 8);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_HIDDEN);
    show_touch();
}

void draw(lv_timer_t *)
{
    if (wifi_visible()) return;
    const auto s = channel.read();
    if (!s.sequence || s.sequence == rendered) return;
    show_touch();
    if (!rendered) {
        Row &chip = rows[3], &r = rows[4];
        const auto &f = s.memory.flash;
        gauge(chip, f.layout);
        if (f.layout.total) {
            update(chip.values, chip.value_text, "Total %zu    Reserved %zu    Unallocated tail %zu",
                   f.layout.total / 1024, f.layout.used / 1024, f.layout.free_bytes / 1024);
        } else lv_label_set_text_static(chip.values, "Layout unavailable");
        if (f.chip_bytes)
            update(chip.detail, chip.detail_text, "%lu MiB chip",
                   static_cast<unsigned long>(f.chip_bytes / 1048576));
        gauge(r, f.app);
        if (f.app.total) {
            update(r.values, r.value_text, "App %zu    Image %zu    Free %zu",
                   f.app.total / 1024, f.app.used / 1024, f.app.free_bytes / 1024);
        } else lv_label_set_text_static(r.values, "App size unavailable");
        if (f.chip_bytes && f.app.total) {
            const unsigned pct = (uint64_t{f.app.used} * 10000 + f.chip_bytes / 2) / f.chip_bytes;
            update(r.detail, r.detail_text, "Image / chip %u.%02u%%", pct / 100, pct % 100);
        }
    }
    const auto radio = wifi::view(0);
    if (radio.ip[0])
        update(radio_status, radio_text, "%s  %d dBm", radio.ip, radio.signal);
    else lv_label_set_text_static(radio_status, radio.state ? radio.state : "WiFi starting");
    rendered = s.sequence;
    for (unsigned i = 0; i < 2; ++i) {
        const int load = s.cpu[i];
        if (load < 0) update(cores[i], core_text[i], "CPU%u  --", i);
        else update(cores[i], core_text[i], "CPU%u  %d.%d%%", i, load / 10, load % 10);
    }
    update(com_label, com_text, "COM %s", s.com_mode == 2 ? "DETAIL" : s.com_mode ? "ON" : "OFF");
    update(clock_label, clock_text, "Up %llds  #%lu  %lldus",
           static_cast<long long>(s.uptime_us / 1000000),
           static_cast<unsigned long>(s.sequence), static_cast<long long>(s.sample_us));
    show_heap(rows[0], s.memory.internal);
    show_heap(rows[1], s.memory.internal_dma);
    show_heap(rows[2], s.memory.psram);
}

void sample_click(lv_event_t *)
{
    const auto err = channel.request(Events::SampleNow);
    if (err != ESP_OK) ESP_LOGE("page", "Sample request: %s", esp_err_to_name(err));
    lv_label_set_text_static(status, err == ESP_OK ? "Sample requested" : "Sample request failed");
}

void touch_test(lv_event_t *event)
{
    auto *device = lv_event_get_indev(event);
    if (!device) {
        lv_label_set_text_static(status, "No touch input");
        return;
    }
    lv_point_t point{};
    lv_indev_get_point(device, &point);
    update(status, status_text, "Touch   X %ld    Y %ld",
           static_cast<long>(point.x), static_cast<long>(point.y));
}

bool make_button(int x, const char *text, lv_event_cb_t cb, lv_event_code_t code)
{
    auto *button = lv_button_create(page);
    if (!button) return false;
    auto *caption = lv_label_create(button);
    if (!caption) return false;
    lv_obj_set_style_bg_color(button, lv_color_hex(0xFA862C), LV_STATE_PRESSED);
    lv_obj_set_size(button, 150, 60);
    lv_obj_set_pos(button, x, 516);
    lv_obj_set_style_text_font(caption, &lv_font_montserrat_20, 0);
    lv_label_set_text_static(caption, text);
    lv_obj_center(caption);
    return lv_obj_add_event_cb(button, cb, code, nullptr) != nullptr;
}

esp_err_t delete_timer(void *timer)
{
    DisplayLock guard;
    if (!guard.locked) return ESP_ERR_TIMEOUT;
    lv_timer_delete(static_cast<lv_timer_t *>(timer));
    refresh = nullptr;
    return ESP_OK;
}

esp_err_t delete_page(void *root)
{
    DisplayLock guard;
    if (!guard.locked) return ESP_ERR_TIMEOUT;
    close_wifi();
    if (input) {
        lv_indev_remove_event_cb_with_user_data(input, pressed, page);
        if (touch.hooked) esp_lv_adapter_set_touch_callbacks(input, nullptr);
    }
    input = nullptr;
    touch = {};
    dot = touch_info = nullptr;
    lv_obj_delete(static_cast<lv_obj_t *>(root));
    for (auto &row : rows) row = {};
    clock_label = status = radio_status = page = nullptr;
    cores[0] = cores[1] = com_label = nullptr;
    rendered = 0;
    return ESP_OK;
}
} // namespace

Events &events() { return channel; }

esp_err_t start_panel(Resources &)
{
    // The BSP owns the boot-lifetime adapter, panel and touch device.
    // Never initialize a second adapter after a partial vendor startup.
    if (display) return ESP_OK;
    if (attempted) return ESP_ERR_INVALID_STATE;
    attempted = true;
    // Keep the 7B display defaults, but undo the BSP's two touch mirrors
    // for this panel. LVGL hit testing and the marker share the same input.
    bsp_display_cfg_t config{
        // The adapter's C default macro omits callbacks, rejected by C++ -Werror.
        .lv_adapter_cfg = {
            .task_stack_size = ESP_LV_ADAPTER_DEFAULT_STACK_SIZE,
            .task_priority = ESP_LV_ADAPTER_DEFAULT_TASK_PRIORITY,
            .task_core_id = ESP_LV_ADAPTER_DEFAULT_TASK_CORE_ID,
            .tick_period_ms = ESP_LV_ADAPTER_DEFAULT_TICK_PERIOD_MS,
            .task_min_delay_ms = ESP_LV_ADAPTER_DEFAULT_TASK_MIN_DELAY_MS,
            .task_max_delay_ms = ESP_LV_ADAPTER_DEFAULT_TASK_MAX_DELAY_MS,
            .stack_in_psram = true,
            .auto_sleep = {
                .enable = false,
                .mode = ESP_LV_ADAPTER_AUTO_SLEEP_MODE_DISABLED,
                .idle_timeout_ms = ESP_LV_ADAPTER_DEFAULT_AUTO_SLEEP_TIMEOUT_MS,
                .callbacks = {},
            },
        },
        .rotation = ESP_LV_ADAPTER_ROTATE_180,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL,
        .touch_flags = {.swap_xy = 0, .mirror_x = 0, .mirror_y = 0},
    };
    display = bsp_display_start_with_config(&config);
    if (display) checkpoint(Stage::Panel);
    return display ? ESP_OK : ESP_FAIL;
}

esp_err_t start_page(Resources &owner)
{
    if (!display || page || refresh) return ESP_ERR_INVALID_STATE;
    DisplayLock guard;
    if (!guard.locked) return ESP_ERR_TIMEOUT;
    if (lv_display_get_color_format(display) != LV_COLOR_FORMAT_RGB888 ||
        lv_display_get_horizontal_resolution(display) != 1024 ||
        lv_display_get_vertical_resolution(display) != 600) {
        ESP_LOGE("page", "Unexpected display format or resolution");
        return ESP_ERR_INVALID_STATE;
    }
    auto *screen = lv_display_get_screen_active(display);
    if (!screen) return ESP_ERR_INVALID_STATE;
    page = lv_obj_create(screen);
    if (!page) return ESP_ERR_NO_MEM;
    auto err = owner.track(page_lease, page, delete_page);
    if (err != ESP_OK) {
        lv_obj_delete(page);
        page = nullptr;
        return err;
    }
    lv_obj_set_size(page, lv_pct(100), lv_pct(100));
    lv_obj_center(page);
    lv_obj_set_style_bg_color(page, lv_color_hex(0x102333), 0);
    lv_obj_set_style_text_color(page, lv_color_hex(0xE5F2F4), 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_radius(page, 0, 0);

    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_text_font(page, &lv_font_montserrat_20, 0);
    auto *title = label_at(32, 6, "P4JK V2 / KiB");
    cores[0] = label_at(182, 6, "CPU0  --");
    cores[1] = label_at(333, 6, "CPU1  --");
    com_label = label_at(484, 6, "COM OFF");
    if (!cores[0] || !cores[1] || !com_label) return ESP_ERR_NO_MEM;
    lv_obj_set_style_text_color(cores[0], lv_color_hex(0x62D5FF), 0);
    lv_obj_set_style_text_color(cores[1], lv_color_hex(0xFFCD70), 0);
    touch_info = label_at(0, 0, "");
    clock_label = label_at(0, 0, "");
    radio_status = label_at(32, 552, "");
    status = label_at(32, 515, "1024 x 600    RGB888");
    if (!title || !touch_info || !clock_label || !status || !radio_status) return ESP_ERR_NO_MEM;
    lv_obj_set_style_text_color(title, lv_color_hex(0x5CD8BB), 0);
    lv_obj_set_size(clock_label, 360, 26);
    lv_label_set_long_mode(clock_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(clock_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(clock_label, LV_ALIGN_TOP_RIGHT, -32, 6);
    lv_obj_align(touch_info, LV_ALIGN_TOP_RIGHT, -32, 37);
    if (!make_row(rows[0], 73, "Internal RAM") ||
        !make_row(rows[1], 159, "DMA   /   subset of internal RAM") ||
        !make_row(rows[2], 245, "PSRAM") ||
        !make_row(rows[3], 331, "Flash layout   /   partitions + reserved space") ||
        !make_row(rows[4], 417, "Firmware   /   running app partition") ||
        !make_button(524, "WiFi", open_wifi, LV_EVENT_CLICKED) ||
        !make_button(684, "Refresh", sample_click, LV_EVENT_CLICKED) ||
        !make_button(844, "Touch test", touch_test, LV_EVENT_PRESSING))
        return ESP_ERR_NO_MEM;
    dot = lv_obj_create(page);
    if (!dot) return ESP_ERR_NO_MEM;
    lv_obj_remove_style_all(dot);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(dot, 16, 16);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0xFF3636), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    input = bsp_display_get_input_dev();
    if (input) {
        esp_lv_adapter_touch_callbacks_t callbacks{};
        callbacks.custom_touch_read = read_touch;
        touch.hooked = esp_lv_adapter_set_touch_callbacks(input, &callbacks) == ESP_OK;
        lv_indev_add_event_cb(input, pressed, LV_EVENT_PRESSED, page);
    }
    draw(nullptr);
    refresh = lv_timer_create(draw, 250, nullptr);
    if (!refresh) return ESP_ERR_NO_MEM;
    err = owner.track(timer_lease, refresh, delete_timer);
    if (err != ESP_OK) {
        lv_timer_delete(refresh);
        refresh = nullptr;
        return err;
    }
    return bsp_display_backlight_on();
}

esp_err_t pause_page()
{
    if (!refresh) return ESP_OK;
    DisplayLock guard;
    if (!guard.locked) return ESP_ERR_TIMEOUT;
    lv_timer_pause(refresh);
    return ESP_OK;
}
}

// Observe the BSP's existing initialization sequence without taking driver ownership.
extern "C" {
esp_err_t __real_esp_lv_adapter_init(const esp_lv_adapter_config_t *);
lv_display_t *__real_esp_lv_adapter_register_display(const esp_lv_adapter_display_config_t *);
lv_indev_t *__real_esp_lv_adapter_register_touch(const esp_lv_adapter_touch_config_t *);

esp_err_t __wrap_esp_lv_adapter_init(const esp_lv_adapter_config_t *cfg)
{
    if (!cfg) return __real_esp_lv_adapter_init(cfg);
    auto options = *cfg;
    // The adapter rounds milliseconds down to ticks. Avoid a zero-tick spin.
    constexpr uint32_t tick_ms = (1000U + configTICK_RATE_HZ - 1) / configTICK_RATE_HZ;
    if (options.task_min_delay_ms < tick_ms) options.task_min_delay_ms = tick_ms;
    if (options.task_max_delay_ms < options.task_min_delay_ms)
        options.task_max_delay_ms = options.task_min_delay_ms;
    const auto err = __real_esp_lv_adapter_init(&options);
    if (err == ESP_OK) v2::checkpoint(v2::Stage::Lvgl);
    return err;
}

lv_display_t *__wrap_esp_lv_adapter_register_display(const esp_lv_adapter_display_config_t *cfg)
{
    if (!cfg) return __real_esp_lv_adapter_register_display(cfg);
    auto options = *cfg;
    if (options.tear_avoid_mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL)
        options.profile.use_psram = true;
    auto *result = __real_esp_lv_adapter_register_display(&options);
    if (result) {
        v2::observe_display(result);
        v2::checkpoint(v2::Stage::Display);
    }
    return result;
}

lv_indev_t *__wrap_esp_lv_adapter_register_touch(const esp_lv_adapter_touch_config_t *cfg)
{
    auto *result = __real_esp_lv_adapter_register_touch(cfg);
    if (result) v2::checkpoint(v2::Stage::Touch);
    return result;
}
}
