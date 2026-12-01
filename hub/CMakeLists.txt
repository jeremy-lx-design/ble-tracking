# Built from the repository root CMakeLists.txt.
add_executable(bletrack-hub src/main.c)
target_link_libraries(bletrack-hub PRIVATE bletrack_common)
