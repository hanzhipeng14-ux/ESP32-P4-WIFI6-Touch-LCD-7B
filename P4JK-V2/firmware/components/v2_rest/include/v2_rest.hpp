#pragma once
#include "v2_memory.hpp"
#include <cstdint>
namespace v2::rest {
enum Mode : uint8_t { Idle, Drive, Park, Extra, Done };
enum Action : uint8_t { Driving, Resting, Restart, ResetLearning, ToggleLearning, ToggleMargin };
struct Entry {
    uint32_t utc,drive,rest,metres,gap,short_stop,creep;
    int32_t delta;
    uint8_t kind,reason;
};
struct Status {
    uint32_t drive,rest,metres,margin,serial;
    Mode mode;
    bool locked,stopped,uncertain,alarm,expand,error,pending,archive,learning,automatic,clock;
    int result;
};
struct Insight { int mean; unsigned count; };
esp_err_t start(Resources &);
esp_err_t stop();
void tick();
Status status();
bool command(Action,int delta,unsigned reason,uint32_t serial);
Entry history(unsigned index);
Insight insight(unsigned reason);
}
