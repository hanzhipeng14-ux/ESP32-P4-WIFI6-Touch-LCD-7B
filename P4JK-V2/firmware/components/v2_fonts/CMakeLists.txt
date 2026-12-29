# P2: keep the desktop backend disabled. Only the delayed probe calls FreeType.
idf_component_register(SRCS "fonts.cpp" INCLUDE_DIRS "include"
    REQUIRES lvgl__lvgl PRIV_REQUIRES espressif__freetype v2_storage v2_trace esp_timer heap freertos)
target_compile_definitions(${COMPONENT_LIB} PRIVATE TF_FONT_LINK_ONLY=1)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=p4_font_link_probe")
