idf_component_register(SRCS "clock.cpp" INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_timer esp_netif lwip freertos v2_trace)
