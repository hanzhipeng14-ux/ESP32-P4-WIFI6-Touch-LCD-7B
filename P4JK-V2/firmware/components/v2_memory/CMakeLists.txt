idf_component_register(SRCS "memory.cpp" INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_timer heap app_update bootloader_support spi_flash esp_partition)
