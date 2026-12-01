# jcl-esp-base: building blocks for fixed-footprint ESP-IDF firmware.
if(ESP_PLATFORM)
    idf_component_register(INCLUDE_DIRS "include")
    return()
endif()
