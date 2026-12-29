idf_component_register(SRCS "storage.cpp" "card.c" INCLUDE_DIRS "include"
    REQUIRES v2_memory PRIV_REQUIRES v2_trace esp_driver_sdmmc sdmmc fatfs heap freertos esp_timer)
