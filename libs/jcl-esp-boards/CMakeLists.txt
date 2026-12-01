# jcl-esp-boards: board profiles (pins, capabilities, probing). ESP-IDF.
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_board.c"
                           INCLUDE_DIRS "include"
                           REQUIRES jcl-esp-base esp_driver_gpio esp_driver_i2c)
    return()
endif()
