cmake_minimum_required(VERSION 3.16)

# jcl-* libraries used by the firmware (git submodules under ../libs)
set(EXTRA_COMPONENT_DIRS
    ../libs/jcl-json
    ../libs/jcl-fonts
    ../libs/jcl-esp-base)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(bletrack-node)
