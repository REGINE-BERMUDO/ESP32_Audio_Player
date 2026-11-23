# This file was automatically generated for projects
# without default 'CMakeLists.txt' file.

idf_component_register(
    SRCS "main.c" "cloud_playlist.c" "mp3_player.c" "oled_display.c"
         "player_buttons.c" "player_ui.c" "sd_card.c" "wifi_connection.c"
    REQUIRES fatfs
    esp_driver_spi
    esp_driver_sdspi
    esp_driver_i2s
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
)
