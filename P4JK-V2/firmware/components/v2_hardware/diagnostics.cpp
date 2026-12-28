#include "v2_diagnostics.hpp"
#include "bsp/esp32_p4_wifi6_touch_lcd_7b.h"
#include "bsp/display.h"
#include "lvgl.h"
#include "esp_log.h"
#include <cstdio>

namespace v2 {
namespace {
Events channel;
lv_display_t *display = nullptr;
lv_obj_t *page = nullptr;
struct Row {
    lv_obj_t *bar, *percent, *values, *detail;
    char percent_text[16], value_text[96], detail_text[80];
    unsigned last;
};
Row rows[4]{};
lv_obj_t *clock_label = nullptr;
lv_obj_t *status = nullptr;
char clock_text[96], status_text[64];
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
    const int n = std::snprintf(buffer, N, format, args...);
    if (n < 0 || static_cast<size_t>(n) >= N) {
        ESP_LOGE("page", "Label formatting failed or truncated");
        lv_label_set_text_static(label, "Format error");
        return;
    }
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
    r.values = label_at(32, y + 56, "");
    r.detail = label_at(0, 0, "");
    r.bar = lv_bar_create(page);
    if (!r.percent || !r.values || !r.detail || !r.bar) return false;
    lv_obj_align(r.percent, LV_ALIGN_TOP_RIGHT, -32, y);
    lv_obj_align(r.detail, LV_ALIGN_TOP_RIGHT, -32, y + 56);
    lv_obj_set_style_text_color(r.detail, lv_color_hex(0xB0C7D9), 0);
    lv_obj_set_pos(r.bar, 32, y + 34);
    lv_obj_set_size(r.bar, 960, 12);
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

void draw(lv_timer_t *)
{
    const auto s = channel.read();
    if (!s.sequence || s.sequence == rendered) return;
    if (!rendered) {
        Row &r = rows[3];
        const auto &f = s.memory.flash;
        gauge(r, f.app);
        if (f.app.total) {
            update(r.values, r.value_text, "App %zu    Image %zu    Free %zu",
                   f.app.total / 1024, f.app.used / 1024, f.app.free_bytes / 1024);
        } else lv_label_set_text_static(r.values, "App size unavailable");
        if (f.chip_bytes) {
            update(r.detail, r.detail_text, "Flash chip %lu MiB",
                   static_cast<unsigned long>(f.chip_bytes / 1048576));
        } else lv_label_set_text_static(r.detail, "Flash chip N/A");
    }
    rendered = s.sequence;
    update(clock_label, clock_text, "Up %lld s    #%lu    %lld us",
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
    lv_obj_set_size(button, 210, 60);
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
    lv_obj_delete(static_cast<lv_obj_t *>(root));
    for (auto &row : rows) row = {};
    clock_label = status = page = nullptr;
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
    display = bsp_display_start();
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
    auto *title = label_at(32, 20, "P4JK V2   /   MEMORY   /   KiB");
    clock_label = label_at(0, 0, "");
    status = label_at(32, 534, "1024 x 600    RGB888");
    if (!title || !clock_label || !status) return ESP_ERR_NO_MEM;
    lv_obj_set_style_text_color(title, lv_color_hex(0x5CD8BB), 0);
    lv_obj_align(clock_label, LV_ALIGN_TOP_RIGHT, -32, 20);
    if (!make_row(rows[0], 68, "Internal RAM") ||
        !make_row(rows[1], 178, "DMA   /   subset of internal RAM") ||
        !make_row(rows[2], 288, "PSRAM") ||
        !make_row(rows[3], 398, "Flash   /   running app partition") ||
        !make_button(562, "Refresh", sample_click, LV_EVENT_CLICKED) ||
        !make_button(786, "Touch test", touch_test, LV_EVENT_PRESSING))
        return ESP_ERR_NO_MEM;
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
