#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
// Single worker owns the card, VFS registration and power handle.
esp_err_t tf_mount(unsigned *width, unsigned *khz);
esp_err_t tf_capacity(uint64_t *total, uint64_t *available);
esp_err_t tf_eject(void);
bool tf_cleanup_failed(void);
#ifdef __cplusplus
}
#endif
