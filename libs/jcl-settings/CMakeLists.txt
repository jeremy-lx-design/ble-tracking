# jcl-settings: settings registry, transactions and connectors (RPC, OSC). ESP-IDF.
cmake_minimum_required(VERSION 3.16)
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/jcl_settings.c" "src/jcl_settings_rpc.c" "src/jcl_settings_osc.c"
                           INCLUDE_DIRS "include"
                           REQUIRES jcl-json jcl-devrpc jcl-esp-base lwip)
    return()
endif()
