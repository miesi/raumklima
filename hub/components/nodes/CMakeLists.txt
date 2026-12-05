idf_component_register(SRCS "nodes.c" "nodes_logic.c"
                       INCLUDE_DIRS "include"
                       REQUIRES rkproto
                       PRIV_REQUIRES appcfg timesync bt nvs_flash mbedtls metrics health esp_timer esp_hw_support log)
