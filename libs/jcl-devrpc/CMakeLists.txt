# jcl-devrpc: device management RPC (BLE GATT + signed MQTT), adoption and auth.
# ESP-IDF: device side. Desktop: host side (see below).
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_rpc.c"
                           INCLUDE_DIRS "include"
                           REQUIRES jcl-json jcl-esp-base bt mbedtls esp_timer esp_system)
    return()
endif()
