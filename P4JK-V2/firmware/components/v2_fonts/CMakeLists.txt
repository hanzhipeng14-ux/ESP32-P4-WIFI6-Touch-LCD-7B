idf_component_register(SRCS "fonts.cpp" INCLUDE_DIRS "include"
    REQUIRES lvgl__lvgl PRIV_REQUIRES v2_cpu_guard v2_storage v2_trace espressif__freetype heap freertos)
