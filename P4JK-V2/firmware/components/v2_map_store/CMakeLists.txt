idf_component_register(SRCS "pack.cpp" "writeback.cpp" INCLUDE_DIRS "include"
    REQUIRES v2_map_core esp_common PRIV_REQUIRES v2_storage v2_trace v2_map_decode esp_rom esp_timer heap)
