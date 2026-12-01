# jcl-mqtt: minimal blocking MQTT 3.1.1 client (desktop: Windows / macOS / Linux).
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    return() # use esp-mqtt on ESP-IDF
endif()
project(jcl_mqtt C)
add_library(jcl_mqtt STATIC src/jcl_mqtt.c)
target_include_directories(jcl_mqtt PUBLIC include)
if(WIN32)
    target_link_libraries(jcl_mqtt PUBLIC ws2_32)
    target_compile_definitions(jcl_mqtt PRIVATE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN)
endif()
