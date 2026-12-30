idf_component_register(SRCS "diagnostics.cpp" "display_stats.cpp" "wifi_page.cpp" "gesture.cpp" "launcher.cpp" "home_fonts.c"
    EMBED_FILES "gemini.bgr" "faces.a4" INCLUDE_DIRS "include"
    REQUIRES v2_events v2_statusbar PRIV_REQUIRES v2_fonts v2_settings v2_theme esp_lcd esp_timer esp_hw_support v2_trace v2_wifi)

target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_lcd_dpi_panel_register_event_callbacks"
    "-Wl,--wrap=lv_timer_handler"
    "-Wl,--wrap=lv_draw_sw_fill"
    "-Wl,--wrap=lv_draw_sw_label"
    "-Wl,--wrap=lv_draw_sw_layer"
    "-Wl,--wrap=lv_draw_sw_border"
    "-Wl,--wrap=lv_draw_sw_box_shadow"
    "-Wl,--wrap=lv_draw_sw_image"
    "-Wl,--wrap=esp_lv_adapter_init"
    "-Wl,--wrap=esp_lv_adapter_register_display"
    "-Wl,--wrap=esp_lv_adapter_register_touch")
