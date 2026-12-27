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
lv_obj_t *stats = nullptr;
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

void draw(lv_timer_t *)
{
    const auto s = channel.read();
    if (!s.sequence || s.sequence == rendered) return;
    rendered = s.sequence;
    char text[360];
    const int n = std::snprintf(text, sizeof(text),
        "UPTIME   %lld s       SAMPLE   %lu       COST   %lld us\n\n"
        "INTERNAL       %zu KiB free      %zu KiB max block\n"
        "DMA subset     %zu KiB free      %zu KiB max block\n"
        "PSRAM          %zu KiB free      %zu KiB max block",
        static_cast<long long>(s.uptime_us / 1000000),
        static_cast<unsigned long>(s.sequence), static_cast<long long>(s.sample_us),
        s.memory.internal.free_bytes / 1024, s.memory.internal.largest / 1024,
        s.memory.internal_dma.free_bytes / 1024, s.memory.internal_dma.largest / 1024,
        s.memory.psram.free_bytes / 1024, s.memory.psram.largest / 1024);
    if (n < 0 || static_cast<size_t>(n) >= sizeof(text)) {
        ESP_LOGE("page", "Snapshot formatting failed");
        lv_label_set_text(stats, "Snapshot formatting failed");
        return;
    }
    lv_label_set_text(stats, text);
}

void sample_click(lv_event_t *)
{
    const auto err = channel.request(Events::SampleNow);
    if (err != ESP_OK) ESP_LOGE("page", "Sample request: %s", esp_err_to_name(err));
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
    stats = page = nullptr;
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

    auto *title = lv_label_create(page);
    stats = lv_label_create(page);
    auto *button = lv_button_create(page);
    if (!title || !stats || !button) return ESP_ERR_NO_MEM;
    auto *caption = lv_label_create(button);
    if (!caption) return ESP_ERR_NO_MEM;
    lv_label_set_text(title, "P4JK V2     /     SYSTEM BASELINE     /     1024 x 600     RGB888");
    lv_obj_set_style_text_color(title, lv_color_hex(0x5CD8BB), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 48, 48);
    lv_obj_set_style_text_line_space(stats, 16, 0);
    lv_obj_align(stats, LV_ALIGN_LEFT_MID, 48, 0);
    lv_obj_set_size(button, 210, 56);
    lv_obj_align(button, LV_ALIGN_BOTTOM_LEFT, 48, -48);
    lv_label_set_text(caption, "Sample memory");
    lv_obj_center(caption);
    if (!lv_obj_add_event_cb(button, sample_click, LV_EVENT_CLICKED, nullptr))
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
