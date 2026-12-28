idf_component_register(SRCS "monitor.cpp" "transport.c" INCLUDE_DIRS "include"
    REQUIRES v2_events PRIV_REQUIRES v2_trace v2_wifi esp_https_server esp_http_server
    esp_timer esp_app_format esp_hw_support nvs_flash mbedtls mdns)
