idf_component_register(SRCS "Remote.cpp" "Chinese.cpp" "icon.c" "usb_input.c" "ble.c" "mirror.c"
    INCLUDE_DIRS "." REQUIRES brookesia_core board
    PRIV_REQUIRES esp_partition usb esp_http_server esp_driver_jpeg esp_timer esp_netif spiffs fatfs
                  bt esp_hid esp_hosted esp_wifi nvs_flash esp_http_client mbedtls espressif__libpng espressif__esp_new_jpeg espressif__cjson
    EMBED_TXTFILES "remote.html" WHOLE_ARCHIVE)
