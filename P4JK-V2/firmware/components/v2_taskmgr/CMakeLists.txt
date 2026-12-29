idf_component_register(SRCS "task_manager.cpp" "test_app.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_memory PRIV_REQUIRES v2_map_app v2_statusbar v2_hardware v2_system v2_trace lvgl__lvgl heap)
