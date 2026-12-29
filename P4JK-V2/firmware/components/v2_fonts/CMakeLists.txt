# CPU1 watchdog isolation build. Keep the sources, but register no worker or font backend.
set(TF_FONT_BACKEND_ENABLED OFF)
if(TF_FONT_BACKEND_ENABLED)
    idf_component_register(SRCS "fonts.cpp" INCLUDE_DIRS "include"
        REQUIRES lvgl__lvgl PRIV_REQUIRES v2_storage v2_trace espressif__freetype heap freertos)
else()
    idf_component_register()
endif()
