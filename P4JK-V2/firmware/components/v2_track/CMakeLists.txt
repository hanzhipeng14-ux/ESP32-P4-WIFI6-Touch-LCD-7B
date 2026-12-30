idf_component_register(SRCS "record.cpp" "store.cpp" "upload.cpp" "history.cpp"
    INCLUDE_DIRS "include" REQUIRES v2_memory
    PRIV_REQUIRES v2_map_core v2_sensors v2_storage v2_wifi v2_trace esp_http_client mbedtls esp_timer heap esp_rom esp_hw_support nvs_flash)
