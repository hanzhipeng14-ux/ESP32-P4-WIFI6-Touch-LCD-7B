idf_component_register(SRCS "trace.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_memory PRIV_REQUIRES heap freertos esp_timer esp_hw_support esp_app_format)
