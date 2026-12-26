#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void remote_start(void);
void usb_start(void);
int usb_count(void);
void hid_input(bool mouse, const uint8_t *p, size_t len);
void input_release(void);
bool post_touch(int x,int y,int down);
bool post_text(const char *text);
void ble_scan(void);
void ble_choose(int index);
void ble_info(char *out,size_t size);
void mirror_toggle(void);
void mirror_info(char *out,size_t size);
void mirror_tick(void);
#ifdef __cplusplus
}
#endif
