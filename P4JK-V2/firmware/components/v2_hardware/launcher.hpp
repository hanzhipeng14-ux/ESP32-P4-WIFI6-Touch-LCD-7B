#pragma once
#include "lvgl.h"
#include "v2_wifi.hpp"
#include "v2_diagnostics.hpp"

namespace v2::launcher {
enum class Face { Clock, Date, Status, Text };
const lv_font_t *font(Face face);
bool mount(lv_obj_t *page, const Desktop &hooks);
void reset();
void back();
void draw(const Sample &sample, const wifi::View &radio);
unsigned layout();
}
