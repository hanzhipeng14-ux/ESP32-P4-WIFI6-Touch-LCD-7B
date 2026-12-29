#pragma once
#include "v2_events.hpp"
#include "v2_wifi.hpp"
#include "lvgl.h"
#include <ctime>

namespace v2::statusbar {
// Single LVGL coordinator, called under display lock. No per-app timers.
constexpr int height=44;
constexpr int content_height=600-height-36;
using Navigate = void (*)(bool wireless);
using Refresh = void (*)();
bool mount(lv_display_t *display, const lv_font_t *font, Navigate go, Refresh update);
void detach();
void show();
void hide();
void refresh();
bool visible();
void draw(const Sample &sample,const wifi::View &radio,int hz_tenths,const std::tm *local);
}
