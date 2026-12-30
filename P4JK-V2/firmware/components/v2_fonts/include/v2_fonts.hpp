#pragma once
#include "lvgl.h"

namespace v2::fonts {
enum class Role { Status, Detail, Body, Menu, Title, Date, Clock, Number, Wifi,
                  Section, Selected, Hint, Button, Library, LibraryNumber, Count };
// Called on the LVGL thread. Every role has a permanent, built-in fallback.
// Library and LibraryNumber have no built-in subset, so every glyph comes
// from the TF card.
const lv_font_t *face(Role role, const lv_font_t *fallback);
void poll();
void reset();
}
