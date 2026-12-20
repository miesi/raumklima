# raumklima node firmware (NCS v3.4.3, Zephyr). Board: xiao_nrf54l15/nrf54l15/cpuapp.
cmake_minimum_required(VERSION 3.20.0)

# Bosch BSEC3 (IAQ of the BME680, README "BME680 with BSEC"): closed binary under the Bosch
# license, not in the repository. Used if the unpacked download is in node/third_party/bsec3 or
# hub/third_party/bsec3 (git-ignored). By building with it you accept the Bosch license terms.
set(RK_BSEC_DIR "")
foreach(d "${CMAKE_CURRENT_SOURCE_DIR}/third_party/bsec3" "${CMAKE_CURRENT_SOURCE_DIR}/../hub/third_party/bsec3")
    if(NOT RK_BSEC_DIR AND EXISTS "${d}/release_bin/IAQ/bin/gcc/Cortex_M33F/libalgobsec.a")
        set(RK_BSEC_DIR "${d}/release_bin/IAQ")
    endif()
endforeach()
if(RK_BSEC_DIR)
    # the library is built for the hard float ABI (Cortex_M33F)
    list(APPEND EXTRA_CONF_FILE "${CMAKE_CURRENT_SOURCE_DIR}/bsec.conf")
endif()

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

if(RK_BSEC_DIR)
    message(STATUS "BSEC3 found in ${RK_BSEC_DIR} - IAQ for the BME680")
    # Bosch BME68x SensorAPI (BSD-3-Clause): downloaded, pinned and SHA256-checked, the same
    # files as hub/components/bosch_bme68x
    set(bme68x_rev "80ea120a8b8ac987d7d79eb68a9ed796736be845")   # BME68x_SensorAPI v4.4.8
    set(bme68x_url "https://raw.githubusercontent.com/boschsensortec/BME68x_SensorAPI/${bme68x_rev}")
    set(dl "${CMAKE_CURRENT_BINARY_DIR}/bosch")
    function(fetch url dst sha256)
        if(EXISTS "${dst}")
            file(SHA256 "${dst}" have)
            if(have STREQUAL sha256)
                return()
            endif()
        endif()
        message(STATUS "downloading ${url}")
        file(DOWNLOAD "${url}" "${dst}" EXPECTED_HASH SHA256=${sha256} STATUS st TLS_VERIFY ON)
        list(GET st 0 rc)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "download failed: ${url}: ${st}")
        endif()
    endfunction()
    fetch("${bme68x_url}/bme68x.c"      "${dl}/bme68x/bme68x.c"      bad525ea57fe57a5d7dda19d287781bcbab50fdbf2dedea737c16b206cbe0157)
    fetch("${bme68x_url}/bme68x.h"      "${dl}/bme68x/bme68x.h"      09ed6babf92955ced360790958e2e2f03efb85bc4f0a8a864a4151a905eaf0ca)
    fetch("${bme68x_url}/bme68x_defs.h" "${dl}/bme68x/bme68x_defs.h" 5f59c0bafbcc416c091a1a1cc40bb7362f0b48ea02ac7fa5197813f491de01aa)
    fetch("${bme68x_url}/LICENSE"       "${dl}/bme68x/LICENSE"       56df116398e0b72a12ae353d93002d29175583590283ced2c2510e3d8075546f)

    # Bosch ships each config as bsec_iaq.c with the same symbol: one copy per sample rate.
    # 3.3 V supply, 4 days history (as the hub); 300 s = ULP, 3 s = LP.
    foreach(rate 300s 3s)
        set(src "${RK_BSEC_DIR}/config/bme680/bme680_iaq_33v_${rate}_4d/bsec_iaq.c")
        file(READ "${src}" cfg)
        string(REPLACE "#include \"bsec_iaq.h\"" "#include <stdint.h>" cfg "${cfg}")
        string(REPLACE "bsec_config_iaq" "rk_bsec_config_${rate}" cfg "${cfg}")
        file(WRITE "${dl}/bsec_config_${rate}.c.tmp" "${cfg}")
        file(COPY_FILE "${dl}/bsec_config_${rate}.c.tmp" "${dl}/bsec_config_${rate}.c" ONLY_IF_DIFFERENT)
        target_sources(app PRIVATE "${dl}/bsec_config_${rate}.c")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}")
    endforeach()

    target_sources(app PRIVATE src/iaq.c "${dl}/bme68x/bme68x.c")
    target_include_directories(app PRIVATE "${dl}/bme68x" "${RK_BSEC_DIR}/inc")
    target_compile_definitions(app PRIVATE RK_BSEC=1)
    add_library(algobsec STATIC IMPORTED)
    set_target_properties(algobsec PROPERTIES IMPORTED_LOCATION "${RK_BSEC_DIR}/bin/gcc/Cortex_M33F/libalgobsec.a")
    target_link_libraries(app PRIVATE algobsec)
else()
    message(STATUS "BSEC3 not found - BME680 without IAQ (node/README.md)")
endif()
