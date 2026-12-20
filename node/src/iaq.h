// BME680 or BME690 with Bosch BSEC3 (README "BSEC (IAQ)"). Only in a build with RK_BSEC.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { IAQ_NONE, IAQ_BME680, IAQ_BME690 } iaq_chip_t;

typedef struct {
    int64_t at_ms;        // uptime of the last BSEC result, -1: none yet
    uint8_t accuracy;     // IAQ accuracy 0..3
    float iaq, static_iaq, co2eq_ppm, gas_ohm;
    float voc;            // BME680: breath VOC equivalent (ppm); BME690 LP: TVOC equivalent (ppb)
    bool has_voc;         // BME690 in ULP: no VOC output
    float t, rh, p_hpa;   // heat compensated temperature and humidity, pressure
    bool stabilized, run_in_done;
} iaq_values_t;

// Finds the chip for BSEC: a BME690 (chip ID 0x61, variant 2), else a BME680 (variant 0); bus
// i2c22, then i2c30; 0x76, then 0x77. Reads only chip ID and variant.
iaq_chip_t iaq_find(void);
// iaq_find(), then BSEC, then the chip init (soft reset); starts the BSEC thread.
// lp: 3 s sample period (LP), else 300 s (ULP). 0 if BSEC runs.
int iaq_start(bool lp);
bool iaq_running(void);
iaq_chip_t iaq_chip(void);
int iaq_period_s(void);
void iaq_get(iaq_values_t *v);
// "BME690, BSEC 3.x.y.z, ULP 300 s, i2c22 0x76"
const char *iaq_info(void);
// saves the BSEC state now (also each 4 h)
int iaq_save(void);
