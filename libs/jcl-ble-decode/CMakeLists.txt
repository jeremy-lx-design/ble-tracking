# jcl-ble-decode: decoders for what BLE devices broadcast (Apple Continuity / Find My, ...). Portable C.
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/apple.c" INCLUDE_DIRS "include")
    return()
endif()
project(jcl_ble_decode C)
add_library(jcl_ble_decode STATIC src/apple.c)
target_include_directories(jcl_ble_decode PUBLIC include)
