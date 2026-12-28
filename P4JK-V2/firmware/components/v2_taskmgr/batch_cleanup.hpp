#pragma once
#include "v2_app.hpp"

namespace v2::taskmgr {
struct BatchCleanup {
    app::Id ids[app::capacity]{};
    app::Id first_failed{};
    size_t total{}, next{}, failed{};
    esp_err_t error{ESP_OK};
    bool retry{};

    void collect(bool failed_only)
    {
        *this = {};
        retry = failed_only;
        app::Info items[app::capacity]{};
        const auto count = app::list(items,app::capacity);
        for (size_t i = 0; i < count; ++i) {
            const auto &item = items[i];
            if (retry && item.state != app::State::CleanupFailed) continue;
            size_t j = total++;
            while (j && ids[j-1] < item.id) {
                ids[j] = ids[j-1];
                --j;
            }
            ids[j] = item.id;
        }
    }

    void record(esp_err_t result)
    {
        if (result != ESP_OK && ++failed == 1) {
            first_failed = ids[next];
            error = result;
        }
        ++next;
    }
};
}
