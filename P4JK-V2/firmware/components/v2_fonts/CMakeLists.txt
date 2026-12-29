# P1: retain the same FreeType entry points under --gc-sections without calling them.
idf_component_register(SRCS "fonts.cpp" INCLUDE_DIRS "include"
    REQUIRES lvgl__lvgl PRIV_REQUIRES espressif__freetype)
target_compile_definitions(${COMPONENT_LIB} PRIVATE TF_FONT_LINK_ONLY=1)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=p4_font_link_probe")
