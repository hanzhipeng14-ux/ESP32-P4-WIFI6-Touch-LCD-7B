idf_component_register(SRCS "statusbar.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_events v2_wifi lvgl__lvgl PRIV_REQUIRES v2_storage v2_sensors)
