#pragma once
#include "v2_memory.hpp"

namespace v2::wifi {
enum class Action { idle, scan, join, disconnect, reconnect, forget };
struct Network {
    char name[33];
    int8_t signal;
    uint8_t auth;
};
enum class Baseline : uint8_t { busy, cold, warm, connected };
struct View {
    const char *state;
    const char *scan_status;
    char connected[33], ip[16];
    int signal;
    unsigned count, generation;
    Network selected;
    bool manual, shared, saved_match, profiles_full;
    Baseline baseline;
};
// One non-copyable token per APP/OTA client. Acquire schedules startup;
// wait for view().ip before network I/O. Release only after closing sockets.
struct Demand {
    enum class Mode { network, scan_only, map };
    explicit Demand(Mode mode = Mode::network) : mode_(mode) {}
    Demand(const Demand &) = delete;
    Demand &operator=(const Demand &) = delete;
private:
    Mode mode_;
    uint32_t session = 0;
    friend esp_err_t acquire(Demand &);
    friend bool hold_online(Demand &);
    friend void release(Demand &);
    friend View view(unsigned);
};
esp_err_t acquire(Demand &client);
bool hold_online(Demand &client);
void release(Demand &client);
esp_err_t set_manual(bool on);
esp_err_t start(Resources &);
esp_err_t stop();
View view(unsigned index);
const char *security(uint8_t auth);
bool request(Action action, const Network &network = {}, const char *digits = "", uint32_t parent = 0);
void close_list();
}
