idf_component_register(SRCS "tf_page.cpp" "settings_font.c" EMBED_FILES "settings.a4" INCLUDE_DIRS "include"
    REQUIRES lvgl__lvgl PRIV_REQUIRES v2_rest v2_track v2_map_config v2_fonts v2_trace v2_storage v2_file_server v2_sensors v2_theme heap)
