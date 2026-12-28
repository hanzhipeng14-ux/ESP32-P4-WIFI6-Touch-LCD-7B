idf_component_register(SRCS "diagnostics.cpp" "wifi_page.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_events PRIV_REQUIRES v2_monitor v2_trace v2_wifi)
