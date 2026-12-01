# Built from the repository root CMakeLists.txt.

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
    src/remote.c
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
