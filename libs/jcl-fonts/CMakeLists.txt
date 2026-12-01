# jcl-fonts: monospace bitmap fonts (Spleen 8x16, 12x24, 16x32), ASCII. Portable C.
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_fonts.c" INCLUDE_DIRS "include")
    return()
endif()
project(jcl_fonts C)
add_library(jcl_fonts STATIC src/jcl_fonts.c)
target_include_directories(jcl_fonts PUBLIC include)
