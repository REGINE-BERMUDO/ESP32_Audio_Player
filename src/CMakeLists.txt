# This file was automatically generated for projects
# without default 'CMakeLists.txt' file.

FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.*)

idf_component_register(
    SRCS ${app_sources}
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
