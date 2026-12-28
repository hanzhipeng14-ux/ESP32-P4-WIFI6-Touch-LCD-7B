// Host-only cases for the production state machine. Include v2_hardware/include.
#include "v2_gesture.hpp"
#include <cassert>
#ifdef NDEBUG
#error Gesture checks require assertions
#endif

int main()
{
    using namespace v2::gesture;
    Swipe s;
    s.press(800, edge - 1, 0, false);
    assert(s.update(800,400,100,true) == Action::None);
    s.press(800,580,0,true);
    assert(s.update(800,400,100,true) == Action::None);
    s.press(800,edge,0,false);
    assert(s.update(800,edge-79,100,true) == Action::Cancel);
    s.press(800,edge,0,false);
    assert(s.update(800,edge-80,100,true) == Action::Home);
    assert(s.update(800,edge-80,101,true) == Action::None);
    s.press(800,580,0,false);
    assert(s.update(800,480,401,true) == Action::Home);
    s.press(800,580,0,false);
    assert(s.update(800,480,100,false) == Action::None);
    assert(s.update(810,480,449,false) == Action::None);
    assert(s.update(810,480,450,false) == Action::Manager);
    assert(s.update(810,480,460,true) == Action::None);
    s.press(800,580,0,false);
    assert(s.update(800,480,100,false) == Action::None);
    assert(s.update(800,450,420,false) == Action::None);
    assert(s.update(800,450,500,true) == Action::Home);
    s.press(800,580,0,false);
    assert(s.update(800,420,timeout_ms,true) == Action::Cancel);
    s.press(800,580,0,false);
    assert(s.update(700,520,100,false) == Action::Cancel);
    assert(s.update(800,420,200,true) == Action::None);
    s.press(800,580,0,false);
    assert(s.update(800,420,50,false) == Action::None);
    assert(s.update(800,460,100,true) == Action::Cancel);
    s.press(800,580,UINT32_MAX-100,false);
    assert(s.update(800,420,5,true) == Action::Home);
    s.press(800,580,0,false);
    assert(s.cancel() == Action::Cancel && s.cancel() == Action::None);
}
