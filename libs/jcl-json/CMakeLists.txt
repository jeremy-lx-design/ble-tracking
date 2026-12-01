# jcl-json: allocation-free JSON writer + jsmn-based reader. Portable C.
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_json.c" INCLUDE_DIRS "include")
    return()
endif()
project(jcl_json C)
add_library(jcl_json STATIC src/jcl_json.c)
target_include_directories(jcl_json PUBLIC include)
