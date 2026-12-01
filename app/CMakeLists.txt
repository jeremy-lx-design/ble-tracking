# Built from the repository root CMakeLists.txt.


add_executable(bletrack
    src/main.c
    src/ui.c
    src/ui_live.c
    src/settings.c)
target_include_directories(bletrack PRIVATE src)
target_link_libraries(bletrack PRIVATE cimgui jcl_deskui jcl_devhost_ui jcl_devhost jcl_ota_host jcl_devrpc_host
                                       jcl_blelink bletrack_common)
if(WIN32)
    set_target_properties(bletrack PROPERTIES WIN32_EXECUTABLE $<CONFIG:Release>)
    if(MSVC)
        target_link_options(bletrack PRIVATE $<$<CONFIG:Release>:/ENTRY:mainCRTStartup>)
        target_compile_options(bletrack PRIVATE /W3)
    endif()
endif()
