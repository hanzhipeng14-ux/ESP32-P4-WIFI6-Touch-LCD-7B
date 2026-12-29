#pragma once
#include <cstdint>

namespace v2::gesture {
constexpr int width = 1024, height = 600, strip = 36, edge = height - strip;
constexpr int distance = 60, jitter = 16;
constexpr uint32_t hold_ms = 350, timeout_ms = 2000;
enum class Action : uint8_t { None, Home, Manager, Cancel };

using Observer=void (*)(int,int,int,int,int);
inline Observer observer{};

class Swipe {
    int x0{}, y0{}, anchor_x{}, anchor_y{}, peak{};
    uint32_t started{}, anchored{};
    bool active{}, valid{};
    static int magnitude(int n) { return n < 0 ? -n : n; }
    Action finish(Action a) { active = false; return a; }
public:
    void press(int x, int y, uint32_t now, bool consumed)
    {
        active = !consumed && x >= 0 && x < width && y >= edge && y < height;
        valid = false;
        x0 = x;
        y0 = y;
        peak = 0;
        started = now;
    }
    Action cancel() { return active ? finish(Action::Cancel) : Action::None; }
    Action update(int x, int y, uint32_t now, bool released)
    {
        if (!active) return Action::None;
        if (now - started >= timeout_ms || x < 0 || x >= width || y < 0 || y >= height)
            return cancel();
        const int up = y0 - y, side = magnitude(x - x0);
        if ((side > jitter && 2 * up < 3 * side) || peak - up > jitter) return cancel();
        if (up > peak) peak = up;
        if (up < distance) {
            valid = false;
            return released ? cancel() : Action::None;
        }
        if (!valid || magnitude(x - anchor_x) > jitter || magnitude(y - anchor_y) > jitter) {
            anchored = now;
            anchor_x = x;
            anchor_y = y;
            valid = true;
        }
        if (now - anchored >= hold_ms) return finish(Action::Manager);
        return released ? finish(Action::Home) : Action::None;
    }
};
static_assert(sizeof(Swipe) <= 128);
}
