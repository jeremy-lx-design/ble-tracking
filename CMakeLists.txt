# Desktop builds: the config/viewer app and the hub. (Firmware: see firmware/, ESP-IDF.)
cmake_minimum_required(VERSION 3.20)
project(bletrack C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BLETRACK_BUILD_APP "Build the desktop app" ON)
option(BLETRACK_BUILD_HUB "Build the hub" ON)

include(FetchContent)

# cJSON 1.7.19. MIT.
FetchContent_Declare(cjson
    URL https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.19.tar.gz
    SOURCE_SUBDIR _no_cmake_)
FetchContent_MakeAvailable(cjson)
add_library(cjson STATIC ${cjson_SOURCE_DIR}/cJSON.c)
target_include_directories(cjson PUBLIC ${cjson_SOURCE_DIR})

# Shared by app and hub: MQTT client, tracking engine, floorplan.
add_library(bletrack_common STATIC
    common/mqtt.c
    common/tracker.c
    common/floorplan.c)
target_include_directories(bletrack_common PUBLIC common proto)
target_link_libraries(bletrack_common PUBLIC cjson)
if(WIN32)
    target_link_libraries(bletrack_common PUBLIC ws2_32)
    target_compile_definitions(bletrack_common PUBLIC _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN)
else()
    target_link_libraries(bletrack_common PUBLIC m)
endif()

if(BLETRACK_BUILD_APP)
    add_subdirectory(app)
endif()
if(BLETRACK_BUILD_HUB)
    add_subdirectory(hub)
endif()
