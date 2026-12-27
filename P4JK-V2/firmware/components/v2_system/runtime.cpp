#include "v2_runtime.hpp"
#include "esp_log.h"

namespace v2 {
esp_err_t Runtime::add(Module &node, Module *requires_node)
{
    if (sealed_ || !node.name || !node.start || !node.quiesce || node.active)
        return ESP_ERR_INVALID_STATE;
    if (node.tick && node.period_us <= 0) return ESP_ERR_INVALID_ARG;
    bool found = !requires_node;
    for (auto *p = tail_; p; p = p->previous) {
        if (p == &node) return ESP_ERR_INVALID_STATE;
        if (p == requires_node) found = true;
    }
    if (!found) return ESP_ERR_NOT_FOUND;
    node.previous = tail_;
    tail_ = &node;
    return ESP_OK;
}

esp_err_t Runtime::start()
{
    if (current_ || !tail_) return ESP_ERR_INVALID_STATE;
    sealed_ = true;
    while (current_ != tail_) {
        auto *node = tail_;
        while (node->previous != current_) node = node->previous;
        current_ = node; // even a partially initialized node must unwind
        node->quiet = false;
        const esp_err_t result = node->start(node->resources);
        if (result != ESP_OK) {
            ESP_LOGE("runtime", "%s start: %s", node->name, esp_err_to_name(result));
            const esp_err_t cleanup = stop();
            if (cleanup != ESP_OK) ESP_LOGE("runtime", "rollback: %s", esp_err_to_name(cleanup));
            return result;
        }
        node->active = true;
        node->next_us = 0;
    }
    return ESP_OK;
}

int64_t Runtime::dispatch(int64_t now_us)
{
    int64_t deadline = INT64_MAX;
    for (auto *p = current_; p; p = p->previous) {
        if (!p->active || p->quiet || !p->tick) continue;
        if (now_us >= p->next_us) {
            p->next_us = now_us + p->period_us; // skip missed intervals
            p->tick();
        }
        if (p->next_us < deadline) deadline = p->next_us;
    }
    return deadline;
}

esp_err_t Runtime::stop()
{
    while (current_) {
        auto &node = *current_;
        esp_err_t result = ESP_OK;
        if (!node.quiet) {
            result = node.quiesce();
            node.quiet = (result == ESP_OK);
        }
        if (result == ESP_OK) result = node.resources.drain();
        if (result != ESP_OK) {
            ESP_LOGE("runtime", "%s cleanup blocked: %s, %zu leases, %zu bytes",
                     node.name, esp_err_to_name(result), node.resources.count(), node.resources.bytes());
            return result;
        }
        node.active = false;
        current_ = node.previous;
    }
    return ESP_OK;
}
}
