#pragma once
#include "v2_events.hpp"

namespace v2::monitor {
void bind(Events &events);
esp_err_t start(Resources &);
void tick();
esp_err_t stop();
}
