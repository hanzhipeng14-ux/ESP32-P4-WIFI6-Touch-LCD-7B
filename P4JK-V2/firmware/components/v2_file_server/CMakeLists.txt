idf_component_register(SRCS "server.cpp" "http.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_memory PRIV_REQUIRES v2_storage v2_wifi v2_trace esp_netif lwip esp_timer heap freertos)
