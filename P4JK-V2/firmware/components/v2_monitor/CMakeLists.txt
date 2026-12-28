idf_component_register(SRCS "monitor.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_events PRIV_REQUIRES v2_hardware v2_trace v2_wifi esp_timer esp_app_format esp_hw_support)
