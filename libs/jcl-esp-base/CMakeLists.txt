# jcl-esp-base: building blocks for fixed-footprint ESP-IDF firmware.
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_esp_base.c" INCLUDE_DIRS "include" REQUIRES esp_timer esp_system)
    return()
endif()
