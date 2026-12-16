cmake_minimum_required(VERSION 3.16.0)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(IDF_TARGET STREQUAL "esp32s3")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_SOURCE_DIR}/dependencies.esp32s3.lock")
endif()
project(ESP32_Audio_Player)

if(IDF_TARGET STREQUAL "esp32s3" AND CMAKE_C_COMPILER_ID STREQUAL "GNU"
   AND CMAKE_C_COMPILER_VERSION VERSION_EQUAL "15.2.0")
    # GCC's register allocator crashes with -Og in the unused ESP-IDF RGB driver.
    idf_component_get_property(lcd_target esp_lcd COMPONENT_LIB)
    set_property(SOURCE "$ENV{IDF_PATH}/components/esp_lcd/rgb/esp_lcd_panel_rgb.c"
                 TARGET_DIRECTORY ${lcd_target} APPEND PROPERTY COMPILE_OPTIONS -O1)
endif()
