#include "v2_app.hpp"

namespace v2::app {
namespace {
struct Slot {
    Id id = 0;
    Definition hooks{};
    Resources resources{};
    State state = State::Starting;
    bool stopped = false;
    esp_err_t error = ESP_OK;
};

Slot slots[capacity]{};
Id last_id = 0;

bool foreground_reserved()
{
    for (const auto &slot : slots)
        if (slot.id && slot.state != State::Suspended && slot.state != State::CleanupFailed)
            return true;
    return false;
}

Slot *find(Id id)
{
    if (id)
        for (auto &slot : slots)
            if (slot.id == id) return &slot;
    return nullptr;
}

Info snapshot(const Slot &slot)
{
    return {slot.id, slot.hooks.name, slot.state, slot.resources.count(),
            slot.resources.bytes(), slot.error};
}

esp_err_t cleanup(Slot &slot)
{
    slot.state = State::Ending;
    if (!slot.stopped) {
        slot.error = slot.hooks.stop(slot.id, slot.hooks.context);
        slot.stopped = slot.error == ESP_OK;
    }
    // Never release buffers while the producer might still be using them.
    if (slot.stopped) slot.error = slot.resources.drain();
    if (slot.error != ESP_OK) {
        slot.state = State::CleanupFailed;
        return slot.error;
    }
    slot.hooks = {};
    slot.stopped = false;
    slot.id = 0;
    return ESP_OK;
}

esp_err_t transition(Id id, State from, State busy, State to, Hook Definition::*member)
{
    Slot *slot = find(id);
    if (!slot) return ESP_ERR_NOT_FOUND;
    if (slot->state != from) return ESP_ERR_INVALID_STATE;
    slot->state = busy;
    const auto result = (slot->hooks.*member)(id, slot->hooks.context);
    slot->state = result == ESP_OK ? to : from;
    return result;
}
}

Id foreground()
{
    for (const auto &slot : slots)
        if (slot.id && slot.state == State::Foreground) return slot.id;
    return 0;
}

esp_err_t start(const Definition &definition, Id &out)
{
    out = 0;
    if (!definition.name || !*definition.name || !definition.context ||
        !definition.start || !definition.suspend || !definition.resume || !definition.stop)
        return ESP_ERR_INVALID_ARG;
    Slot *free_slot = nullptr;
    for (auto &slot : slots) {
        if (!slot.id) {
            if (!free_slot) free_slot = &slot;
        } else if (slot.hooks.context == definition.context) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (!free_slot) return ESP_ERR_NO_MEM;
    if (foreground_reserved()) return ESP_ERR_INVALID_STATE;
    if (last_id == UINT64_MAX) return ESP_ERR_INVALID_STATE;
    Slot &slot = *free_slot;
    slot.id = ++last_id;
    slot.hooks = definition;
    slot.state = State::Starting;
    out = slot.id;
    const auto result = slot.hooks.start(slot.id, slot.hooks.context);
    if (result == ESP_OK) slot.state = State::Foreground;
    else cleanup(slot);
    return result;
}

esp_err_t track(Id id, Lease &lease, void *handle, Lease::Release release, size_t bytes)
{
    Slot *slot = find(id);
    if (!slot) return ESP_ERR_NOT_FOUND;
    if (slot->state != State::Starting && slot->state != State::Foreground &&
        slot->state != State::Resuming) return ESP_ERR_INVALID_STATE;
    return slot->resources.track(lease, handle, release, bytes);
}

esp_err_t suspend(Id id)
{
    return transition(id, State::Foreground, State::Suspending, State::Suspended, &Definition::suspend);
}

esp_err_t resume(Id id)
{
    if (foreground_reserved()) return ESP_ERR_INVALID_STATE;
    return transition(id, State::Suspended, State::Resuming, State::Foreground, &Definition::resume);
}

esp_err_t end(Id id)
{
    if (!id || id > last_id) return ESP_ERR_NOT_FOUND;
    Slot *slot = find(id);
    // No gaps in issued IDs. A retired ID never targets a reused slot.
    if (!slot || slot->state == State::Ending) return ESP_OK;
    if (slot->state != State::Foreground && slot->state != State::Suspended &&
        slot->state != State::CleanupFailed) return ESP_ERR_INVALID_STATE;
    return cleanup(*slot);
}

bool query(Id id, Info &out)
{
    Slot *slot = find(id);
    if (!slot) return false;
    out = snapshot(*slot);
    return true;
}

size_t list(Info *out, size_t limit)
{
    size_t total = 0;
    for (const auto &slot : slots) {
        if (!slot.id) continue;
        if (out && total < limit) out[total] = snapshot(slot);
        ++total;
    }
    return total;
}
}
