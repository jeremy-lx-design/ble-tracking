# jcl-ota: pull-based firmware updates with board check and rollback.
# ESP-IDF: device side. Desktop: host side (see below).
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_ota.c"
                           INCLUDE_DIRS "include"
                           REQUIRES jcl-devrpc jcl-esp-base app_update esp_partition mbedtls esp_timer esp_system)
    return()
endif()
