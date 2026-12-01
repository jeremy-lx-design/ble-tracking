# jcl-scene: scene files (walls, openings, typed objects, markers) and the 2D floorplan view of them.
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    return()
endif()
project(jcl_scene C)

if(NOT TARGET cjson)
    include(FetchContent)
    FetchContent_Declare(cjson
        URL https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.19.tar.gz
        SOURCE_SUBDIR _no_cmake_)
    FetchContent_MakeAvailable(cjson)
    add_library(cjson STATIC ${cjson_SOURCE_DIR}/cJSON.c)
    target_include_directories(cjson PUBLIC ${cjson_SOURCE_DIR})
endif()

add_library(jcl_scene STATIC src/scene.c src/floorplan.c)
target_include_directories(jcl_scene PUBLIC include)
target_link_libraries(jcl_scene PUBLIC cjson)
if(NOT WIN32)
    target_link_libraries(jcl_scene PUBLIC m)
endif()

if(WIN32)
    target_compile_definitions(jcl_scene PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
