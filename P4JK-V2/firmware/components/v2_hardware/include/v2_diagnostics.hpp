#pragma once
#include "v2_events.hpp"

namespace v2 {
esp_err_t start_panel(Resources &);
esp_err_t start_page(Resources &);
esp_err_t pause_page();
Events &events();
}
