# Desktop builds: the config/viewer app, the scene editor and the hub.
# (Firmware: see firmware/, ESP-IDF.)
cmake_minimum_required(VERSION 3.20)
project(bletrack C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(BLETRACK_BUILD_APP "Build the desktop app" ON)
option(BLETRACK_BUILD_EDITOR "Build the scene editor" ON)
option(BLETRACK_BUILD_HUB "Build the hub" ON)

include(FetchContent)

# cJSON 1.7.19. MIT.
FetchContent_Declare(cjson
    URL https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.19.tar.gz
    SOURCE_SUBDIR _no_cmake_)
FetchContent_MakeAvailable(cjson)
add_library(cjson STATIC ${cjson_SOURCE_DIR}/cJSON.c)
target_include_directories(cjson PUBLIC ${cjson_SOURCE_DIR})

# jcl-* libraries (git submodules under libs/), in dependency order.
add_subdirectory(libs/jcl-mqtt)
add_subdirectory(libs/jcl-scene)
add_subdirectory(libs/jcl-ble-decode)
add_subdirectory(libs/jcl-rftrack)

# Shared by app and hub.
add_library(bletrack_common INTERFACE)
target_include_directories(bletrack_common INTERFACE proto)
target_link_libraries(bletrack_common INTERFACE jcl_mqtt jcl_scene jcl_ble_decode jcl_rftrack)
if(WIN32)
    target_compile_definitions(bletrack_common INTERFACE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN)
endif()

# ---- GUI dependencies (app + editor) ----
if(BLETRACK_BUILD_APP OR BLETRACK_BUILD_EDITOR)
    # cimgui (docking branch) + its pinned Dear ImGui submodule. MIT.
    FetchContent_Declare(cimgui
        GIT_REPOSITORY https://github.com/cimgui/cimgui.git
        GIT_TAG        2a6a93fccd10f275ee9206167dc9698f6f00fac1
        GIT_SUBMODULES imgui
        GIT_SHALLOW    FALSE
        SOURCE_SUBDIR  _no_cmake_)  # sources only; built below

    # GLFW 3.4. zlib license.
    FetchContent_Declare(glfw
        URL https://github.com/glfw/glfw/archive/refs/tags/3.4.tar.gz)

    set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(glfw cimgui)

    set(IMGUI_DIR ${cimgui_SOURCE_DIR}/imgui)
    add_library(cimgui STATIC
        ${cimgui_SOURCE_DIR}/cimgui.cpp
        ${cimgui_SOURCE_DIR}/cimgui_impl.cpp
        ${IMGUI_DIR}/imgui.cpp
        ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_demo.cpp
        ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
        ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
    target_include_directories(cimgui PUBLIC ${cimgui_SOURCE_DIR} ${IMGUI_DIR} ${IMGUI_DIR}/backends)
    target_compile_definitions(cimgui PUBLIC
        IMGUI_DISABLE_OBSOLETE_FUNCTIONS=1
        CIMGUI_NO_EXPORT
        "IMGUI_IMPL_API=extern \"C\""
        CIMGUI_USE_GLFW
        CIMGUI_USE_OPENGL3)
    find_package(OpenGL REQUIRED)
    target_link_libraries(cimgui PUBLIC glfw OpenGL::GL)
endif()

if(BLETRACK_BUILD_APP)
    add_subdirectory(libs/jcl-blelink)
    add_subdirectory(libs/jcl-devrpc)
    add_subdirectory(libs/jcl-ota)
    add_subdirectory(libs/jcl-devhost)
    add_subdirectory(libs/jcl-deskui)
    add_subdirectory(libs/jcl-devhost-ui)
    add_subdirectory(app)
endif()
if(BLETRACK_BUILD_EDITOR)
    add_subdirectory(libs/jcl-scene-editor editor)
endif()
if(BLETRACK_BUILD_HUB)
    add_subdirectory(hub)
endif()
