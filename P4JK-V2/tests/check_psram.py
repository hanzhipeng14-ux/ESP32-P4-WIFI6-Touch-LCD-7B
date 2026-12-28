"""Offline placement checks. No firmware build, device connection or SDK edits."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FW = ROOT / "firmware"
LIB = FW / "managed_components"
ADAPTER = LIB / "espressif__esp_lvgl_adapter/src/display/display_manager.c"
POOL = LIB / "lvgl__lvgl/src/stdlib/builtin/lv_mem_core_builtin.c"
OPTIONS = ("SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y", "SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y",
           "ESP_HOSTED_MEMPOOL_PREFER_SPIRAM=y", "SPIRAM_MALLOC_ALWAYSINTERNAL=0")


def check():
    for name in ("sdkconfig.defaults", "sdkconfig"):
        config = (FW / name).read_text(encoding="utf8").splitlines()
        assert all("CONFIG_"+option in config for option in OPTIONS)
    wifi = (FW / "components/v2_wifi/wifi.cpp").read_text(encoding="utf8")
    assert wifi.count("heap_caps_calloc(") == 2
    for buf in ("aps", "next", "old"):
        assert f"heap_caps_free({buf});" in wifi
    original = ADAPTER.read_bytes()
    hosted = LIB/"espressif__esp_hosted/host/port/esp/freertos/src"
    os_file = hosted/"port_esp_hosted_host_os.c"
    init_file = hosted/"port_esp_hosted_host_init.c"
    original_port = os_file.read_bytes(),init_file.read_bytes()
    tools = ROOT / ".sdk/tools/tools"
    cmake = next(tools.glob("cmake/*/bin/cmake.exe"))
    ninja = next(tools.glob("ninja/*/ninja.exe"))
    with tempfile.TemporaryDirectory(dir=ROOT/".cache") as tmp:
        path = Path(tmp)
        build = path/"out"
        # Mock the IDF component targets; no compiler or firmware targets.
        project = """cmake_minimum_required(VERSION 3.22)
project(placement NONE)
set(CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY ON)
set(CONFIG_SPIRAM_USE_MALLOC ON)
function(idf_component_get_property out name prop)
  if(prop STREQUAL "COMPONENT_LIB")
    set(${out} ${name} PARENT_SCOPE)
  else()
    set(${out} "${managed}/${name}" PARENT_SCOPE)
  endif()
endfunction()
add_library(lvgl__lvgl OBJECT "${pool_file}")
add_library(espressif__esp_lvgl_adapter OBJECT "${manager}")
set_target_properties(lvgl__lvgl espressif__esp_lvgl_adapter PROPERTIES LINKER_LANGUAGE C)
include("${migration}")
set(CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE ON)
set(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM ON)
add_library(espressif__esp_hosted OBJECT "${os_file}" "${init_file}")
set_target_properties(espressif__esp_hosted PROPERTIES LINKER_LANGUAGE C)
include("${wifi_port}")
get_target_property(wifi_selected espressif__esp_hosted SOURCES)
if(NOT wifi_selected STREQUAL "${init_file};${CMAKE_BINARY_DIR}/v2_psram/port_esp_hosted_host_os.c")
  message(FATAL_ERROR "Keep the official Hosted constructor/destructor and replace only the OS port")
endif()
get_target_property(selected espressif__esp_lvgl_adapter SOURCES)
get_source_file_property(flags "${pool_file}" COMPILE_DEFINITIONS)
get_source_file_property(options "${pool_file}" COMPILE_OPTIONS)
if(NOT selected STREQUAL "${CMAKE_BINARY_DIR}/v2_psram/display_manager.c"
   OR NOT flags MATCHES "LV_ATTRIBUTE_LARGE_RAM_ARRAY=EXT_RAM_BSS_ATTR"
   OR NOT options MATCHES "esp_attr.h")
  message(FATAL_ERROR "Wrong placement")
endif()
"""
        (path/"CMakeLists.txt").write_text(project,encoding="utf8")
        args = [str(cmake),"-S",str(path),"-B",str(build),"-G","Ninja",
                f"-DCMAKE_MAKE_PROGRAM={ninja.as_posix()}",f"-Dmanaged={LIB.as_posix()}",
                f"-Dpool_file={POOL.as_posix()}",f"-Dmanager={ADAPTER.as_posix()}",
                f"-Dos_file={os_file.as_posix()}", f"-Dinit_file={init_file.as_posix()}",
                f"-Dwifi_port={FW.as_posix()}/components/v2_wifi/hosted.cmake",
                f"-Dmigration={FW.as_posix()}/components/v2_hardware/psram.cmake"]
        subprocess.run(args,check=True)
        generated = (build/"v2_psram/display_manager.c").read_text(encoding="utf8")
        assert "TRIPLE_PARTIAL && profile->use_psram" in generated
        assert "PSRAM draw allocation failed" in generated
        assert "free(cfg->draw_buf_primary);" in generated
        assert ADAPTER.read_bytes() == original
        port = (build/"v2_psram/port_esp_hosted_host_os.c").read_text(encoding="utf8")
        assert port.count("xTaskCreateWithCaps(") == 2
        assert (port.index("if (external) {") <
                port.index("MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT") <
                port.index("if (!external || task_created != pdPASS)") <
                port.index("MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT"))
        assert "vTaskDeleteWithCaps(*thread_hdl)" in port and "vTaskDelete(*thread_hdl)" not in port
        assert "xTaskCreateStatic(" not in port
        for t in ("sdio_read","sdio_rx_buf","sdio_write","sdio_process_rx","rpc_tx","rpc_rx"):
            assert f'strcmp(tname, "{t}")' in port
        assert original_port == (os_file.read_bytes(),init_file.read_bytes())
    print("PASS: PSRAM config, adapter source selection, LVGL pool and scan cleanup")


if __name__ == "__main__":
    check()
