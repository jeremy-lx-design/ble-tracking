# Built from the repository root CMakeLists.txt.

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

# ---- imgui + cimgui (static) ----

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

# ---- blelink ----

set(BLELINK_SRC blelink/blelink_common.c)
if(WIN32)
    list(APPEND BLELINK_SRC blelink/blelink_winrt.cpp)
else()
    # TODO: blelink_bluez.c (Linux), blelink_corebluetooth.m (macOS)
    list(APPEND BLELINK_SRC blelink/blelink_stub.c)
endif()
add_library(blelink STATIC ${BLELINK_SRC})
target_include_directories(blelink PUBLIC blelink)
if(WIN32)
    target_link_libraries(blelink PUBLIC windowsapp)
    if(MSVC)
        target_compile_options(blelink PRIVATE /EHsc /permissive- /bigobj)
    endif()
endif()

# ---- app ----

add_executable(bletrack
    src/main.c
    src/ui.c
    src/ui_live.c
    src/node.c
    src/system.c
    src/settings.c
    src/sha256.c)
target_include_directories(bletrack PRIVATE src)
target_link_libraries(bletrack PRIVATE cimgui blelink bletrack_common)
if(WIN32)
    target_link_libraries(bletrack PRIVATE bcrypt)
    set_target_properties(bletrack PROPERTIES WIN32_EXECUTABLE $<CONFIG:Release>)
    if(MSVC)
        target_link_options(bletrack PRIVATE $<$<CONFIG:Release>:/ENTRY:mainCRTStartup>)
        target_compile_options(bletrack PRIVATE /W3)
    endif()
endif()
