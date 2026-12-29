idf_component_register(SRCS "wifi.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_memory
    PRIV_REQUIRES v2_clock espressif__esp_hosted heap v2_trace esp_wifi esp_netif esp_event esp_timer nvs_flash freertos)
