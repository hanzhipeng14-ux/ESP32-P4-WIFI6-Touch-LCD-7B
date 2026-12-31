#pragma once
#include "v2_memory.hpp"

namespace v2::storage {
enum class Action { Mount, Refresh, Eject, Clean, Format };
enum class State { Offline, Mounting, Ready, Reading, Formatting, Cleaning, Ejecting, MountFailed, ReadFailed, CleanupFailed };
enum class FormatStep { FormatAndMount, Verify, Directories, Capacity, Scan };
struct View {
    FormatStep step;
    uint32_t elapsed_s;
    State state;
    esp_err_t error;
    uint32_t revision;
    uint64_t total, available;
    unsigned width, khz;
    uint64_t bytes[7];
    uint32_t files[7];
    uint32_t removed;
    bool indexed;
    Action last;
    bool busy() const { return state==State::Formatting || state==State::Cleaning || state==State::Mounting || state==State::Reading || state==State::Ejecting; }
    bool attached() const { return state==State::Ready || state==State::ReadFailed; }
};
esp_err_t start(Resources &);
esp_err_t stop();
View view();
// Single consumer. Reading clears latched events, not in-flight transfers.
struct Activity { State state; bool read,write,error; };
Activity take_activity();
#ifndef P4_SIM
bool claim_fonts(uint32_t epoch);
void release_fonts();
uint32_t font_epoch();
#endif
enum class Owner : uint8_t { Idle, Server, Tiles, Fonts, Record, History, Sync, Write, Preview, Road, Config, Maintenance };
Owner owner();
bool claim_files(Owner who=Owner::Server);
void release_files(bool fonts_changed=true);
esp_err_t request(Action action, uint32_t parent=0);
// Destructive requests require the revision displayed in the confirmation dialog.
esp_err_t confirm(Action action, uint32_t revision, uint32_t parent);
#ifdef P4_SIM
void simulate(bool inserted, bool readable=true, bool full=false);
void complete();
#endif
}
