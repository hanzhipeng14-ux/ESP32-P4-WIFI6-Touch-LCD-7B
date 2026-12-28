# Run after IDF creates the component targets. Keep managed sources pristine.
function(v2_psram_buffers)
    if(NOT CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY OR NOT CONFIG_SPIRAM_USE_MALLOC)
        message(FATAL_ERROR "V2 requires PSRAM malloc and external BSS. Check sdkconfig.defaults.")
    endif()

    # Only the built-in allocator's static pool gets this LVGL attribute.
    idf_component_get_property(lvgl lvgl__lvgl COMPONENT_LIB)
    idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
    set(pool "${lvgl_dir}/src/stdlib/builtin/lv_mem_core_builtin.c")
    file(READ "${pool}" pool_source)
    if(NOT pool_source MATCHES "work_mem_int[^;]*LV_ATTRIBUTE_LARGE_RAM_ARRAY")
        message(FATAL_ERROR "Review LVGL pool placement for this version")
    endif()
    set_property(SOURCE "${pool}" TARGET_DIRECTORY "${lvgl}" APPEND PROPERTY
        COMPILE_OPTIONS "-include" "esp_attr.h")
    set_property(SOURCE "${pool}" TARGET_DIRECTORY "${lvgl}" APPEND PROPERTY
        COMPILE_DEFINITIONS "LV_ATTRIBUTE_LARGE_RAM_ARRAY=EXT_RAM_BSS_ATTR")

    # Adapter 0.6.x ignores profile.use_psram in the partial tear-avoidance path.
    # Adapt exactly one allocation site in a build-local copy. Retain its native
    # alignment, allocation ownership, and cleanup on all paths.
    idf_component_get_property(adapter espressif__esp_lvgl_adapter COMPONENT_LIB)
    idf_component_get_property(dir espressif__esp_lvgl_adapter COMPONENT_DIR)
    set(src "${dir}/src/display/display_manager.c")
    set(dst "${CMAKE_CURRENT_BINARY_DIR}/v2_psram/display_manager.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}" "${pool}")
    get_target_property(files "${adapter}" SOURCES)
    if(NOT src IN_LIST files)
        message(FATAL_ERROR "Review adapter display manager source list")
    endif()
    file(READ "${src}" code)
    set(site "void *buf = display_manager_alloc_draw_buffer(cfg->draw_buf_pixels * color_size, false);")
    string(FIND "${code}" "${site}" first)
    string(FIND "${code}" "${site}" last REVERSE)
    if(first EQUAL -1 OR NOT first EQUAL last)
        message(FATAL_ERROR "Review LVGL adapter partial allocation before updating V2")
    endif()
    set(replacement [=[const bool external = mode == ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL && profile->use_psram;
        void *buf = display_manager_alloc_draw_buffer(cfg->draw_buf_pixels * color_size, external);
        if (!buf && external) {
            ESP_LOGW(TAG, "PSRAM draw allocation failed, falling back to internal RAM");
            buf = display_manager_alloc_draw_buffer(cfg->draw_buf_pixels * color_size, false);
        }]=])
    string(REPLACE "${site}" "${replacement}" adapted "${code}")
    file(CONFIGURE OUTPUT "${dst}" CONTENT "@adapted@" @ONLY)
    list(REMOVE_ITEM files "${src}")
    list(APPEND files "${dst}")
    set_property(TARGET "${adapter}" PROPERTY SOURCES "${files}")
endfunction()

v2_psram_buffers()
