cmake_minimum_required(VERSION 3.22)
project(P4Simulator LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_C_STANDARD 11)
set(F "${CMAKE_CURRENT_SOURCE_DIR}/../firmware")
set(C "${F}/components")
set(H "${C}/v2_hardware")
set(T "${C}/v2_taskmgr")
set(L "${F}/managed_components/lvgl__lvgl")
if(NOT EXISTS "${L}/lvgl.h")
    message(FATAL_ERROR "Missing project LVGL sources")
endif()
add_compile_options(/utf-8 /wd4819 /wd4244 /wd4267)
add_compile_definitions(P4_SIM LV_CONF_SKIP LV_COLOR_DEPTH=24 LV_FONT_MONTSERRAT_20=1
    LV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB LV_USE_STDLIB_SPRINTF=LV_STDLIB_CLIB
    _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
include_directories("${L}" include "${H}" "${T}")
foreach(part v2_events v2_memory v2_system v2_taskmgr v2_trace v2_wifi v2_hardware v2_settings v2_storage v2_file_server)
    include_directories("${C}/${part}/include")
endforeach()
file(GLOB_RECURSE sources CONFIGURE_DEPENDS "${L}/src/*.c")
list(FILTER sources EXCLUDE REGEX "/(drivers|libs|debugging)/")
add_library(lv STATIC "${L}/src/libs/bin_decoder/lv_bin_decoder.c" ${sources})
# Reuse the actual lease implementation without the ESP heap probe.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${C}/v2_memory/memory.cpp")
file(READ "${C}/v2_memory/memory.cpp" memory)
string(FIND "${memory}" "esp_err_t Resources::track(" offset)
if(offset LESS 0)
    message(FATAL_ERROR "Resource implementation changed")
endif()
string(SUBSTRING "${memory}" ${offset} -1 leases)
file(CONFIGURE OUTPUT leases.cpp CONTENT "#include \"v2_memory.hpp\"\nnamespace v2 {\n@leases@" @ONLY)
add_executable(P4Simulator main.cpp devices.cpp "${CMAKE_CURRENT_BINARY_DIR}/leases.cpp"
    "${F}/main/desktop.cpp" "${C}/v2_system/app.cpp"
    "${C}/v2_statusbar/statusbar.cpp" "${H}/diagnostics.cpp" "${H}/launcher.cpp" "${H}/home_fonts.c"
    "${C}/v2_file_server/server.cpp" "${C}/v2_file_server/http.cpp"
    "${C}/v2_storage/storage.cpp" "${C}/v2_settings/tf_page.cpp" "${C}/v2_settings/settings_font.c"
    "${H}/wifi_page.cpp" "${H}/gesture.cpp" "${T}/task_manager.cpp" "${T}/test_app.cpp")
target_include_directories(P4Simulator PRIVATE "${C}/v2_statusbar/include")
target_link_libraries(P4Simulator PRIVATE lv user32 gdi32 ws2_32)
configure_file("${C}/v2_settings/settings.a4" "${CMAKE_CURRENT_BINARY_DIR}/settings.a4" COPYONLY)
foreach(asset faces.a4 gemini.bgr)
    configure_file("${H}/${asset}" "${CMAKE_CURRENT_BINARY_DIR}/${asset}" COPYONLY)
endforeach()
