# raumklima-hub - ESP-IDF project file
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(raumklima-hub)

# The panic handler arms the RTC watchdog for 10 s (esp_system/port/panic_handler.c) and the
# core dump must be in flash within that time. With CONFIG_LOG_MAXIMUM_LEVEL_DEBUG the core dump
# code prints one debug line per heap block at 115200 baud - seconds - and the watchdog reset
# cut the dump (VERIFIED on the device: "Core dump data check failed" after an
# other_watchdog reset). Info level for that component only.
idf_component_get_property(coredump_lib espcoredump COMPONENT_LIB)
target_compile_definitions(${coredump_lib} PRIVATE LOG_LOCAL_LEVEL=3)

# SNTP (lwIP defaults: both 0, lwip/src/include/lwip/apps/sntp_opts.h; the ESP port does not set
# them). SNTP_CHECK_RESPONSE=2: accept only the reply to our last request (same server, the
# originate time is our transmit time). SNTP_COMP_ROUNDTRIP=1: correct the time for the round
# trip (RFC 4330). Without it the hub took the server time as it is; Carbon showed steps of
# 232 ms, 260 ms and 4029 ms (hub.ntp_offset_ms, 2026-11-18 to 2026-11-26). The ESP port has
# the sub-second hooks that both need (port/include/lwipopts.h SNTP_GET_SYSTEM_TIME and
# SNTP_SET_SYSTEM_TIME_US). timesync.c asks again after the first sync of a boot, because lwIP
# does not correct a step of more than 34 years (from 1970).
idf_component_get_property(lwip_lib lwip COMPONENT_LIB)
target_compile_definitions(${lwip_lib} PRIVATE SNTP_CHECK_RESPONSE=2 SNTP_COMP_ROUNDTRIP=1)
