#include "SensorManager.hpp"
#include "PinConfig.h"
#include "freertos/FreeRTOS.h"

namespace v2::sensors {
namespace {
struct Slot {
    Snapshot data;
    int64_t last_ms;
    uint32_t generation;
};
Slot slots[capacity]{};
uint32_t serial;
portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
static_assert(sizeof(slots)+sizeof(serial)+sizeof(mux)<=2048);
struct Guard {
    Guard() { portENTER_CRITICAL(&mux); }
    ~Guard() { portEXIT_CRITICAL(&mux); }
};
bool known(Id id) { return id && id<=capacity; }
Slot *lookup(Binding key)
{
    if (!known(key.id) || !key.generation) return nullptr;
    auto &s=slots[key.id-1];
    return s.generation==key.generation ? &s : nullptr;
}
constexpr uint16_t fields[]={
    Latitude|Longitude|Speed|Course|Altitude|Satellites, Temperature|Humidity,
    Lux, Volts|Amps|Watts, Yaw|Pitch|Roll, Pascals|Altitude
};
}

bool bind(Id id, Config cfg, Binding &out)
{
    if (!known(id) || unsigned(cfg.kind)>=sizeof(fields)/sizeof(*fields) ||
        !cfg.period_ms || cfg.stale_ms<cfg.period_ms ||
        (id<=sizeof(local)/sizeof(*local) && local[id-1].kind!=cfg.kind)) return false;
    Guard lock;
    auto &s=slots[id-1];
    if (s.generation || serial==UINT32_MAX) return false;
    for (const auto &other:slots) {
        const auto src=other.data.config.source;
        if (other.generation && src.node==cfg.source.node && src.channel==cfg.source.channel)
            return false;
    }
    s.data.config=cfg;
    s.data.state=State::Waiting;
    s.last_ms=-1;
    s.generation=++serial;
    out={id,s.generation};
    return true;
}

bool stop(Binding key)
{
    Guard lock;
    auto *s=lookup(key);
    if (!s) return false;
    *s={};
    return true;
}

bool due(Binding key, int64_t now_ms)
{
    Guard lock;
    const auto *s=lookup(key);
    return s && now_ms>=0 && (s->last_ms<0 || now_ms-s->last_ms>=s->data.config.period_ms);
}

bool publish(Binding key, int64_t sample_ms, uint16_t valid, const Values &values)
{
    Guard lock;
    auto *s=lookup(key);
    if (!s || sample_ms<=s->last_ms || !valid || (valid & ~fields[unsigned(s->data.config.kind)]))
        return false;
    s->last_ms=s->data.sample_ms=sample_ms;
    s->data.values=values;
    s->data.valid=valid;
    s->data.state=State::Valid;
    return true;
}

bool fail(Binding key, int64_t now_ms, State reason)
{
    if (reason!=State::Offline && reason!=State::Fault && reason!=State::Waiting) return false;
    Guard lock;
    auto *s=lookup(key);
    if (!s || now_ms<=s->last_ms) return false;
    s->last_ms=now_ms;
    s->data.state=reason;
    s->data.valid=0;
    if (reason!=State::Waiting && s->data.errors!=UINT32_MAX) ++s->data.errors;
    return true;
}

bool read(Id id, int64_t now_ms, Snapshot &out)
{
    out={};
    if (!known(id) || now_ms<0) return false;
    {
        Guard lock;
        out=slots[id-1].data;
    }
    if (out.state==State::Valid && (now_ms<out.sample_ms ||
        now_ms-out.sample_ms>=out.config.stale_ms)) {
        out.state=State::Stale;
        out.valid=0;
    }
    if (!out.valid) out.values={};
    return true;
}
}
