idf_component_register(SRCS "Remote.cpp" "Chinese.cpp" "icon.c" "usb_input.c" "ble.c" "mirror.c"
    INCLUDE_DIRS "." REQUIRES brookesia_core board
    PRIV_REQUIRES esp_partition usb esp_http_server esp_driver_jpeg esp_timer esp_netif
                  bt esp_hid esp_hosted esp_wifi nvs_flash
    EMBED_TXTFILES "remote.html" WHOLE_ARCHIVE)
