#pragma once
#include "v2_events.hpp"

namespace v2 {
// Bound once at page startup. Callbacks run under the LVGL lock.
struct Desktop {
    esp_err_t (*home)(uint32_t parent);
    esp_err_t (*manager)(uint32_t parent);
    esp_err_t (*shutdown)();
    esp_err_t (*launch)(uint32_t parent);
    bool (*foreground)();
    esp_err_t (*map)(uint32_t parent) = nullptr;
};
esp_err_t start_diagnostics(Resources &, const Desktop &);
esp_err_t leave_settings(uint32_t parent);
void manager_visible(bool visible, bool resident);
unsigned desktop_scene();
void navigation_error();
esp_err_t start_panel(Resources &);
esp_err_t start_page(Resources &);
esp_err_t pause_page();
Events &events();
}
