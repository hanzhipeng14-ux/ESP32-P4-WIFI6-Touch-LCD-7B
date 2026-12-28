#pragma once
#include <cstdint>

namespace v2::taskmgr {
enum class Choice : uint8_t { Cancel, Restore, Previous, Next, End };
struct CardInput {
    int start_x{}, start_y{};
    bool dragged{}, active{};
    void press(int x, int y)
    {
        start_x = x;
        start_y = y;
        active = true;
        dragged = false;
    }
    void move(int x, int y)
    {
        if (x-start_x > 14 || start_x-x > 14 || y-start_y > 14 || start_y-y > 14)
            dragged = true;
    }
    Choice release(int x, int y)
    {
        if (!active) return Choice::Cancel;
        active = false;
        move(x,y);
        const int dx = x-start_x, up = start_y-y;
        const int side = dx < 0 ? -dx : dx;
        if (!dragged) return Choice::Restore;
        if (up >= 90 && up >= 2*side) return Choice::End;
        if (side >= 64 && side >= 2*(up < 0 ? -up : up))
            return dx < 0 ? Choice::Next : Choice::Previous;
        return Choice::Cancel;
    }
};
}
