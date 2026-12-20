// BME680 with Bosch BSEC3 (README "BME680 with BSEC"). Only in a build with RK_BSEC.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int64_t at_ms;        // uptime of the last BSEC result, -1: none yet
    uint8_t accuracy;     // IAQ accuracy 0..3
    float iaq, static_iaq, co2eq_ppm, bvoc_ppm, gas_ohm;
    float t, rh, p_hpa;   // heat compensated temperature and humidity, pressure
    bool stabilized, run_in_done;
} iaq_values_t;

// Sets up BSEC, then finds a BME680 (chip ID 0x61, variant 0): i2c22, then i2c30, 0x76, then
// 0x77. Starts BSEC in its thread. lp: 3 s sample period (LP), else 300 s (ULP). 0 if BSEC runs.
int iaq_start(bool lp);
bool iaq_running(void);
int iaq_period_s(void);
void iaq_get(iaq_values_t *v);
// "BSEC 3.x.y.z, ULP, i2c22 0x76"
const char *iaq_info(void);
// saves the BSEC state now (also each 4 h)
int iaq_save(void);
