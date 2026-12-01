# Built from the repository root CMakeLists.txt.
add_executable(bletrack-scene
    src/main.c
    src/scene.c
    src/render.c
    src/gl.c
    src/objmesh.c)
target_include_directories(bletrack-scene PRIVATE src)
target_link_libraries(bletrack-scene PRIVATE cimgui cjson)
if(WIN32)
    target_compile_definitions(bletrack-scene PRIVATE _CRT_SECURE_NO_WARNINGS)
    set_target_properties(bletrack-scene PROPERTIES WIN32_EXECUTABLE $<CONFIG:Release>)
    if(MSVC)
        target_link_options(bletrack-scene PRIVATE $<$<CONFIG:Release>:/ENTRY:mainCRTStartup>)
        target_compile_options(bletrack-scene PRIVATE /W3)
    endif()
else()
    target_link_libraries(bletrack-scene PRIVATE m)
endif()
