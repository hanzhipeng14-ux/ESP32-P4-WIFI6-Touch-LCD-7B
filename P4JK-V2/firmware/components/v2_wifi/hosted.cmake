# V2 owns the transport lifetime. Do not edit managed components or IDF.
function(v2_hosted)
    if(NOT CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM OR NOT CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE)
        message(FATAL_ERROR "V2 requires SDIO and external task stack support")
    endif()
    idf_component_get_property(lib espressif__esp_hosted COMPONENT_LIB)
    idf_component_get_property(dir espressif__esp_hosted COMPONENT_DIR)
    set(base "${dir}/host/port/esp/freertos/src/port_esp_hosted_host")
    set(init "${base}_init.c")
    set(os "${base}_os.c")
    get_target_property(files "${lib}" SOURCES)
    if(NOT init IN_LIST files OR NOT os IN_LIST files)
        message(FATAL_ERROR "Review ESP-Hosted port source selection")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${os}" "${init}")
    file(READ "${init}" ctor)
    file(READ "${os}" port)
    string(REPLACE "\r\n" "\n" ctor "${ctor}")
    string(REPLACE "\r\n" "\n" port "${port}")
    string(SHA256 init_hash "${ctor}")
    string(SHA256 os_hash "${port}")
    if(NOT init_hash STREQUAL "232225d570d8c9546b11030d515f7e1b9aa92688d8493d0f6d0e1c54a9c8a618"
       OR NOT os_hash STREQUAL "4a344fc775304a96efeca4e73c52f2defe3bf342df8fb1d5164c3a3ae5b4bf50")
        message(FATAL_ERROR "ESP-Hosted changed. Review constructor, stack ownership and cancellation")
    endif()

    # Use the matching IDF create/delete pair, including internal fallback.
    # Keep NVS and other unrelated tasks on their original internal stacks.
    string(FIND "${port}" "#if H_DFLT_TASK_FROM_SPIRAM" begin)
    string(FIND "${port}" "if (!(*thread_handle))" end)
    string(SUBSTRING "${port}" 0 ${begin} prefix)
    string(SUBSTRING "${port}" ${end} -1 suffix)
    set(create [=[
    *thread_handle = NULL;
    const bool external = tname && (!strcmp(tname, "sdio_read") ||
        !strcmp(tname, "sdio_process_rx") || !strcmp(tname, "sdio_rx_buf") ||
        !strcmp(tname, "sdio_write") || !strcmp(tname, "rpc_rx") || !strcmp(tname, "rpc_tx"));
    if (external) {
        task_created = xTaskCreateWithCaps((TaskFunction_t)start_routine, tname, tstack_size,
            sr_arg, tprio, thread_handle, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!external || task_created != pdPASS) {
        if (external) ESP_LOGW(TAG, "Internal stack fallback: %s", tname);
        task_created = xTaskCreateWithCaps((TaskFunction_t)start_routine, tname, tstack_size,
            sr_arg, tprio, thread_handle, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    ]=])
    string(REPLACE "vTaskDelete(*thread_hdl);" "vTaskDeleteWithCaps(*thread_hdl);" suffix "${suffix}")
    set(adapted "${prefix}${create}${suffix}")
    set(dst "${CMAKE_CURRENT_BINARY_DIR}/v2_psram/port_esp_hosted_host_os.c")
    file(CONFIGURE OUTPUT "${dst}" CONTENT "@adapted@" @ONLY)
    # The removed translation unit contains only automatic init and deinit.
    list(REMOVE_ITEM files "${init}" "${os}")
    list(APPEND files "${dst}")
    set_property(TARGET "${lib}" PROPERTY SOURCES "${files}")
endfunction()

v2_hosted()
