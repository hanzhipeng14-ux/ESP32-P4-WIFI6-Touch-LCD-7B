#pragma once
#include "v2_memory.hpp"

namespace v2::storage {
enum class Action { Mount, Refresh, Eject };
enum class State { Offline, Mounting, Ready, Reading, Ejecting, MountFailed, ReadFailed, CleanupFailed };
struct View {
    State state;
    esp_err_t error;
    uint32_t revision;
    uint64_t total, available;
    unsigned width, khz;
    bool busy() const { return state==State::Mounting || state==State::Reading || state==State::Ejecting; }
    bool attached() const { return state==State::Ready || state==State::ReadFailed; }
};
esp_err_t start(Resources &);
esp_err_t stop();
View view();
esp_err_t request(Action action, uint32_t parent=0);
#ifdef P4_SIM
void simulate(bool inserted, bool readable=true, bool full=false);
void complete();
#endif
}
