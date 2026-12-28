#pragma once
#include "esp_https_server.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t transport_start(esp_err_t (*handler)(httpd_req_t *), unsigned char fingerprint[32]);
esp_err_t transport_stop(void);
#ifdef __cplusplus
}
#endif
