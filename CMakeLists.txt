# adsb-monitor — local flight radar for the Freenove FNK0104S (ESP32-S3, 4.0"
# ST7796 320x480) and the Waveshare ESP32-P4 Touch 7B (1024x600 MIPI-DSI).
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(adsb-monitor)

# LVGL's pool holds widgets, text and draw tasks, none of it for DMA; in PSRAM it
# leaves 64 KB of internal RAM to Wi-Fi.
idf_component_get_property(lvgl lvgl__lvgl COMPONENT_LIB)
# A compile option, as target_compile_definitions drops function-like macros.
target_compile_options(${lvgl} PRIVATE "-DLV_MEM_POOL_INCLUDE=<esp_heap_caps.h>"
                       "-DLV_MEM_POOL_ALLOC(size)=heap_caps_malloc(size, MALLOC_CAP_SPIRAM)")

# mianesp's wifimanager includes its own header as wifimanager.h while the file is
# WifiManager.h, which only resolves on a case-insensitive filesystem. compat/
# carries that spelling so the Linux build host compiles it too.
idf_component_get_property(wifimanager wifimanager COMPONENT_LIB)
target_include_directories(${wifimanager} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/compat")
