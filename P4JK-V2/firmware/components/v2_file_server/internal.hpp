#pragma once
#ifdef P4_SIM
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket=SOCKET;
#else
#include "lwip/sockets.h"
using Socket=int;
#endif
#include "v2_file_server.hpp"

namespace v2::files {
struct Session {
    Socket fd;
    uint32_t parent;
    char host[32];
    char header[8192];
    char path[1056], other[1056], temp[1056], backup[1056];
    char chunk[8192];
    char row[3200];
    bool changed;
};
bool running();
void progress(Phase phase,uint64_t done,uint64_t total);
void handle(Session &s);
#ifdef P4_SIM
void sandbox();
#endif
}
