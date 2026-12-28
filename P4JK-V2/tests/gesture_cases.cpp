// Host-only cases for the production state machine. Include v2_hardware/include.
#include "v2_gesture.hpp"
#include "../firmware/components/v2_taskmgr/card_input.hpp"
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
    assert(s.update(800,edge-59,100,true) == Action::Cancel);
    s.press(800,edge,0,false);
    assert(s.update(800,edge-60,100,true) == Action::Home);
    assert(s.update(800,edge-60,101,true) == Action::None);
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

    using v2::taskmgr::Choice;
    v2::taskmgr::CardInput card;
    card.press(600,350);
    assert(card.release(601,353) == Choice::Restore);
    assert(card.release(601,353) == Choice::Cancel);
    card.press(600,350);
    card.move(620,350);
    assert(card.release(600,350) == Choice::Cancel);
    card.press(600,350);
    assert(card.release(536,350) == Choice::Next);
    card.press(600,350);
    assert(card.release(664,350) == Choice::Previous);
    card.press(600,350);
    assert(card.release(600,261) == Choice::Cancel);
    card.press(600,350);
    assert(card.release(600,260) == Choice::End);
    card.press(600,350);
    assert(card.release(530,260) == Choice::Cancel);
    card.press(600,350);
    assert(card.release(600,450) == Choice::Cancel);
}
