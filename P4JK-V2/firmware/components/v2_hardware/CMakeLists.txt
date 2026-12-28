idf_component_register(SRCS "diagnostics.cpp" "wifi_page.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_events PRIV_REQUIRES v2_trace v2_wifi)

target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_lv_adapter_init"
    "-Wl,--wrap=esp_lv_adapter_register_display"
    "-Wl,--wrap=esp_lv_adapter_register_touch")
