idf_component_register(SRCS "main.cpp" "desktop.cpp"
    PRIV_REQUIRES v2_rest v2_track v2_clock v2_cpu_guard v2_monitor v2_file_server v2_storage v2_system v2_wifi v2_hardware v2_taskmgr v2_memory v2_events esp_timer freertos)
