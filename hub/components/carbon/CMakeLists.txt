idf_component_register(SRCS "carbon.c" "collectd_proto.c" "collectd_psa.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES appcfg core esp_event health knx metrics sensors netmgr timesync netlog lwip
                                     esp_timer esp_system esp_hw_support heap mbedtls)
