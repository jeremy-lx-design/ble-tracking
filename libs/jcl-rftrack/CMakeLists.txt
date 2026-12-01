# jcl-rftrack: RF indoor positioning (propagation model fit, Bayesian grid filter, anchors,
# calibration, identity across rotating addresses). Portable C.
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    return()
endif()
project(jcl_rftrack C)
foreach(dep jcl_scene jcl_ble_decode)
    if(NOT TARGET ${dep})
        message(FATAL_ERROR "jcl-rftrack needs ${dep}: add it before jcl-rftrack (add_subdirectory)")
    endif()
endforeach()
add_library(jcl_rftrack STATIC src/tracker.c)
target_include_directories(jcl_rftrack PUBLIC include)
target_link_libraries(jcl_rftrack PUBLIC jcl_scene jcl_ble_decode cjson)

if(WIN32)
    target_compile_definitions(jcl_rftrack PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
