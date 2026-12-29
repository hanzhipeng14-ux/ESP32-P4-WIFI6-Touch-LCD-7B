#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { TF_READ=1, TF_WRITE=2, TF_ERROR=4 };
unsigned tf_take_activity(void);
// Single worker owns the card, VFS registration and power handle.
esp_err_t tf_mount(unsigned *width, unsigned *khz);
esp_err_t tf_capacity(uint64_t *total, uint64_t *available);
esp_err_t tf_eject(void);
bool tf_cleanup_failed(void);
esp_err_t tf_format(void);
esp_err_t tf_prepare_dirs(void);
esp_err_t tf_scan(uint64_t *bytes, uint32_t *files);
esp_err_t tf_clean(uint32_t *removed);
#ifdef __cplusplus
}
#endif
