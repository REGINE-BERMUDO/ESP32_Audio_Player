# This file was automatically generated for projects
# without default 'CMakeLists.txt' file.

if(POCKET_BT_RECEIVER)
    idf_component_register(SRCS "bluetooth_receiver.c"
                           REQUIRES bt nvs_flash esp_driver_uart esp_driver_gpio)
    return()
endif()

if(IDF_TARGET STREQUAL "esp32s3")
    set(USB_COMPONENT esp_driver_usb_serial_jtag)
endif()

idf_component_register(
    SRCS "main.c" "player_playlist.c" "mp3_player.c" "oled_display.c"
         "player_buttons.c" "player_ui.c" "sd_card.c" "wifi_connection.c"
         "player_sources.c" "usb_library.c" "cloud_library.c"
    REQUIRES fatfs
    esp_driver_spi
    esp_driver_sdspi
    esp_driver_i2s
    esp_driver_uart
    esp_driver_gpio
    esp_driver_i2c
    esp_lcd
    lvgl__lvgl
    esp_timer
    sdmmc
    esp_wifi
    esp_event
    esp_netif
    nvs_flash
    esp_http_client
    mbedtls
    spiffs
    ${USB_COMPONENT}
)
