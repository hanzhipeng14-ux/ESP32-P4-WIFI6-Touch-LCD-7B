idf_component_register(SRCS "SensorManager.cpp" "Detection.cpp" "Battery.cpp" "Gauge.cpp" "GPS.cpp"
    INCLUDE_DIRS "include" PRIV_REQUIRES nvs_flash v2_clock freertos esp_driver_gpio esp_rom esp_driver_uart esp_timer heap v2_trace)
