#pragma once
#include "v2_memory.hpp"

namespace v2::wifi {
enum class Action { idle, scan, join, disconnect, reconnect, forget };
struct Network {
    char name[33];
    int8_t signal;
    uint8_t auth;
};
struct View {
    const char *state;
    const char *scan_status;
    char connected[33], ip[16];
    int signal;
    unsigned count, generation;
    Network selected;
};
esp_err_t start(Resources &);
esp_err_t stop();
View view(unsigned index);
const char *security(uint8_t auth);
bool request(Action action, const Network &network = {}, const char *digits = "", uint32_t parent = 0);
void close_list();
}
