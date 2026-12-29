#pragma once
#include <cstdio>
#include "lvgl.h"
#define EXT_RAM_BSS_ATTR
#define ESP_LOGW(tag,...) std::fprintf(stderr,__VA_ARGS__)
#define ESP_LOGE ESP_LOGW
inline const char *esp_err_to_name(int) { return "simulation error"; }
inline bool bsp_display_lock(int) { return true; }
inline void bsp_display_unlock() {}
inline lv_indev_t *bsp_display_get_input_dev() { return lv_indev_get_next(nullptr); }
inline void esp_lv_adapter_set_touch_callbacks(lv_indev_t *,void *) {}
inline int bsp_display_backlight_on() { return 0; }
