# jcl-ota: pull-based firmware updates with board check and rollback.
# ESP-IDF: device side. Desktop: host side (see below).
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_ota.c"
                           INCLUDE_DIRS "include"
                           REQUIRES jcl-devrpc jcl-esp-base app_update esp_partition mbedtls esp_timer esp_system)
    return()
endif()

# ---- host side ----
project(jcl_ota C)
if(NOT TARGET jcl_devrpc_host)
    message(FATAL_ERROR "jcl-ota (host) needs jcl_devrpc_host: add jcl-devrpc first")
endif()
add_library(jcl_ota_host STATIC src/jcl_ota_host.c)
target_include_directories(jcl_ota_host PUBLIC include)
target_link_libraries(jcl_ota_host PUBLIC jcl_devrpc_host)
if(WIN32)
    target_compile_definitions(jcl_ota_host PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
