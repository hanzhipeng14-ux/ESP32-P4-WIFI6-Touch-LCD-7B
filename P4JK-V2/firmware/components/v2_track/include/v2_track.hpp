#pragma once
#include "v2_memory.hpp"
#include <cstdint>
namespace v2::track {
esp_err_t start(Resources &);
esp_err_t stop();
void sample();
enum class Action { Record, Upload, Show, Days, Color, Width, Reload, Sync };
struct Status {
    bool record,upload,show,configured,online,live,busy,error;
    unsigned days,color,width,pending,lost,checked,missing,repaired;
    uint32_t last;
    bool paused;
};
Status status();
void command(Action);
struct Dot { int32_t x,y; uint8_t age; bool cut; };
// Snapshot ownership stays with the caller. No I/O or waiting in the UI.
void viewport(bool open,double x,double y,double radius,bool interacting);
uint32_t generation();
unsigned snapshot(Dot *out,unsigned capacity,uint32_t &revision);
}
