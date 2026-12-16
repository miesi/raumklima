# raumklima node firmware (NCS v3.4.3, Zephyr). Board: xiao_nrf54l15/nrf54l15/cpuapp.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(rk_node)

# the radio protocol code is shared with the hub
set(P ${CMAKE_CURRENT_SOURCE_DIR}/../protocol)
target_include_directories(app PRIVATE ${P}/include)
target_sources(app PRIVATE
    src/main.c
    src/ow.c
    src/battery.c
    src/display.c
    src/lcdtest.c
    src/epdtest.c
    src/nodelogic.c
    src/fb.c
    ${P}/src/rk_bthome.c
    ${P}/src/rk_ccm_psa.c
    ${P}/src/rk_selftest.c)
