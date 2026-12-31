idf_component_register(SRCS "rest.cpp" INCLUDE_DIRS "include" REQUIRES v2_memory
    PRIV_REQUIRES v2_sensors v2_storage v2_trace esp_timer esp_hw_support nvs_flash esp_rom freertos)
