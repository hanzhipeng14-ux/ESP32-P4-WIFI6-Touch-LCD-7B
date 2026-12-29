#include "v2_trace.hpp"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <cstdio>
#include <new>
#include <cinttypes>

namespace v2::trace {
namespace {
struct Event {
    Tag tag;
    int64_t start, end;
    uint32_t id, parent;
    Snapshot delta;
    int32_t result, remaining;
};
constexpr uint32_t burst=4096, minimum=224;
uint32_t capacity=minimum;
Event *ring;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
uint32_t ids, written, floor_seq, generation;
Snapshot snapshot()
{
    return {int32_t(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
            int32_t(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT)),
            int32_t(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))};
}
bool identifier(const char *s)
{
    if (!s || !*s) return false;
    for (; *s; ++s) {
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
            (*s >= '0' && *s <= '9') || *s == '_' || *s == '-' || *s == '.') continue;
        return false;
    }
    return true;
}
}

// Only the main task changes mode. Writers use the same lock when
// publishing so an in-flight operation cannot enter a later session.
bool enable(bool on)
{
    if (on == (ring != nullptr)) return true;
    Event *next_ring = nullptr;
    uint32_t count=burst;
    if (on) {
        constexpr unsigned caps=MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        if (heap_caps_get_free_size(caps)<4*1024*1024+sizeof(Event)*burst) count=minimum;
        void *storage = heap_caps_malloc(sizeof(Event)*count,caps);
        if (!storage && count!=minimum) {
            count=minimum;
            storage=heap_caps_malloc(sizeof(Event)*count,caps);
        }
        if (!storage) return false;
        next_ring = new (storage) Event[count]{};
    }
    portENTER_CRITICAL(&lock);
    auto *previous = ring;
    capacity=count;
    ring = next_ring;
    floor_seq = written;
    if (++generation == 0) ++generation;
    portEXIT_CRITICAL(&lock);
    heap_caps_free(previous);
    return true;
}

uint32_t head()
{
    portENTER_CRITICAL(&lock);
    const auto result = written;
    portEXIT_CRITICAL(&lock);
    return result;
}

uint32_t unavailable_through()
{
    portENTER_CRITICAL(&lock);
    const auto result = written - floor_seq > capacity ? written - capacity : floor_seq;
    portEXIT_CRITICAL(&lock);
    return result;
}

bool point(Tag tag, int64_t at, uint32_t parent, esp_err_t result, int32_t value)
{
    portENTER_CRITICAL(&lock);
    const bool active = ring != nullptr;
    if (active) {
        if (++ids == 0) ++ids;
        ring[written++ % capacity] = Event{tag, at, at, ids, parent, {}, result, value};
    }
    portEXIT_CRITICAL(&lock);
    return active;
}

Operation begin(Tag tag, uint32_t parent)
{
    portENTER_CRITICAL(&lock);
    if (++ids == 0) ++ids;
    const auto id = ids;
    const auto session = ring ? generation : 0;
    portEXIT_CRITICAL(&lock);
    if (!session) return {tag, 0, id, parent, {}, 0};
    auto before = snapshot();
    return {tag, esp_timer_get_time(), id, parent, before, session};
}

void finish(Operation &op, esp_err_t result, int32_t remaining)
{
    if (!op.id || !op.generation) { op.id = 0; return; }
    const auto end = esp_timer_get_time();
    const auto after = snapshot();
    Event event{op.tag, op.start, end, op.id, op.parent,
                {op.before.ram - after.ram, op.before.dma - after.dma, op.before.psram - after.psram},
                result, remaining};
    portENTER_CRITICAL(&lock);
    if (ring && op.generation == generation) ring[written++ % capacity] = event;
    portEXIT_CRITICAL(&lock);
    op.id = 0;
}

esp_err_t release_all(const char *app, Resources &owner, uint32_t parent)
{
    auto op = begin({app, "resources", "close_audit"}, parent);
    auto err = owner.drain();
    if (err == ESP_OK && (owner.count() || owner.bytes())) err = ESP_ERR_INVALID_STATE;
    finish(op, err, int32_t(owner.count()));
    return err;
}

uint64_t boot_id()
{
    static const uint64_t boot = (uint64_t(esp_random()) << 32) | esp_random();
    return boot;
}

esp_err_t next(uint32_t cursor, char *out, size_t size, uint32_t &sequence)
{
    if (!out || !size) return ESP_ERR_INVALID_ARG;
    *out = 0;
    portENTER_CRITICAL(&lock);
    const uint32_t head = written;
    if (!ring || cursor >= head || head == floor_seq) {
        portEXIT_CRITICAL(&lock);
        return cursor <= head ? ESP_ERR_NOT_FOUND : ESP_ERR_INVALID_STATE;
    }
    uint32_t pos = head - cursor > capacity ? head - capacity : cursor;
    if (pos < floor_seq) pos = floor_seq;
    const Event e = ring[pos % capacity];
    portEXIT_CRITICAL(&lock);
    const auto version = esp_app_get_description()->version;
    if (!identifier(e.tag.app) || !identifier(e.tag.module) || !identifier(e.tag.name) ||
        !identifier(version)) return ESP_ERR_INVALID_ARG;
    uint8_t mac[6]{};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) return ESP_FAIL;
    const uint64_t boot = boot_id();
    const int n = snprintf(out, size,
        R"({"v":1,"device":"%02x%02x%02x%02x%02x%02x","boot":"%016)" PRIx64
        R"(","firmware":"%s","seq":%u,"lost":%u,"id":%u,"parent":%u,)"
        R"("app":"%s","module":"%s","action":"%s","start":%lld,"end":%lld,)"
        R"("result":%d,"ram":%d,"dma":%d,"psram":%d,"remaining":%d})" "\n",
        unsigned(mac[0]), unsigned(mac[1]), unsigned(mac[2]), unsigned(mac[3]),
        unsigned(mac[4]), unsigned(mac[5]), boot, version,
        unsigned(pos + 1), unsigned(pos - cursor), unsigned(e.id), unsigned(e.parent),
        e.tag.app, e.tag.module, e.tag.name, (long long)e.start, (long long)e.end,
        int(e.result), int(e.delta.ram), int(e.delta.dma), int(e.delta.psram), int(e.remaining));
    if (n < 0 || size_t(n) >= size) {
        *out = 0;
        return ESP_ERR_INVALID_SIZE;
    }
    sequence = pos + 1;
    return ESP_OK;
}
}
