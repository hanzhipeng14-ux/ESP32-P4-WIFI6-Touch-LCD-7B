#pragma once
#include "v2_app.hpp"

namespace v2::taskmgr::test_app {
// Temporary fixture. No automatic startup, tasks, timers or network clients.
esp_err_t launch(uint32_t parent);
bool preview(app::Id id, uint32_t &value);
const char *tag(app::Id id);
esp_err_t finish(app::Id id, uint32_t parent);
esp_err_t shutdown();
}
