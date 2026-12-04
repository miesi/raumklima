# Bosch BME280 SensorAPI (BSD-3-Clause). Not committed to this repo: downloaded at configure
# time from Bosch's GitHub repository, pinned to a commit and checked against SHA256 (the same
# way as components/bosch_bme68x).

set(bme280_rev "c90d419492e26dd95586598a794e65eb2760753a")   # BME280_SensorAPI, 2024-11-05
set(bme280_url "https://raw.githubusercontent.com/boschsensortec/BME280_SensorAPI/${bme280_rev}")
set(dl "${CMAKE_CURRENT_BINARY_DIR}/bosch/bme280")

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

fetch("${bme280_url}/bme280.c"      "${dl}/bme280.c"      7de1e7d3082b85e90db1daa34573ba77553a7caf44e06e216de5216b7ed4fa12)
fetch("${bme280_url}/bme280.h"      "${dl}/bme280.h"      6f144510e103f0ab1a24244a71f7ff8ab7f23147b4899aa7bfd0f526062d2163)
fetch("${bme280_url}/bme280_defs.h" "${dl}/bme280_defs.h" 541bbd32498b8603bc8fe8eafac26b15d09fb032d37448ca88e7aa398d6a0769)
fetch("${bme280_url}/LICENSE"       "${dl}/LICENSE"       8c966978a9f67992e824d0b76381eab42f240c0049881f7bf2b46c2c093191aa)

# BME280_DOUBLE_ENABLE is the API default (bme280_defs.h): results in degC, Pa, %RH as double.
idf_component_register(SRCS "${dl}/bme280.c"
                       INCLUDE_DIRS "${dl}")
