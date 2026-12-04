# The shared radio protocol code of ../../protocol (node and hub use the same C files).
set(p "${CMAKE_CURRENT_LIST_DIR}/../../../protocol")
idf_component_register(SRCS "${p}/src/rk_bthome.c" "${p}/src/rk_ccm_psa.c" "${p}/src/rk_selftest.c"
                       INCLUDE_DIRS "${p}/include"
                       PRIV_REQUIRES mbedtls)
