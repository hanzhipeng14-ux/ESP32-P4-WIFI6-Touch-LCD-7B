#pragma once
#include "lvgl.h"

namespace v2::settings {
enum class Route { Home, Wifi, Monitor };
using Navigate = void (*)(Route);
bool open(lv_obj_t *parent, Navigate navigate);
void close();
void poll();
#ifdef P4_SIM
bool mounted();
bool sharing();
#endif
}
