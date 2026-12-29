# Built-in fonts until the standalone CPU1 guard passes hardware validation.
set(TF_FONT_BACKEND_ENABLED OFF)
if(TF_FONT_BACKEND_ENABLED)
    idf_component_register(SRCS "fonts.cpp" INCLUDE_DIRS "include"
        REQUIRES lvgl__lvgl PRIV_REQUIRES v2_storage v2_trace espressif__freetype heap freertos)
else()
    idf_component_register()
endif()
