# Camera is disabled at compile time for now to save internal RAM: no sources are
# built, and esp_driver_ppa/esp_driver_jpeg/esp_video are no longer linked from
# this component. To re-enable, restore the previous registration below from git
# history and set P4_ENABLE_XIAOZHI_CAMERA to 1 in XiaozhiApp/CMakeLists.txt.
idf_component_register(
    INCLUDE_DIRS "."
)
