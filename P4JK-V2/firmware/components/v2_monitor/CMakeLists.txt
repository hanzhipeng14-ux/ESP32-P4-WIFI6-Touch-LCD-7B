idf_component_register(SRCS "monitor.cpp" "task_memory.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_events PRIV_REQUIRES v2_sensors esp_driver_uart heap v2_hardware v2_trace v2_wifi esp_timer esp_app_format esp_hw_support esp_system)
