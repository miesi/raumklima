// DS18B20 on the 1-Wire bus of a DS2484 (Zephyr w1 API).
#pragma once

#include <stdbool.h>
#include <zephyr/device.h>

#define OW_MAX 3   // node spec: a maximum of 3 DS18B20

typedef struct {
    int n;                    // sensors found (sorted by ROM ID, low to high)
    uint64_t rom[OW_MAX];
    bool valid[OW_MAX];
    float temp_c[OW_MAX];
    int found_total;          // DS18B20 on the bus, also the ones above OW_MAX
} ow_state_t;

// Search the bus, set 10 bit resolution. Returns the number of DS18B20 (at most OW_MAX).
int ow_search(const struct device *w1, ow_state_t *s);
// One conversion on all sensors, then read each one. Sets valid[] and temp_c[].
int ow_measure(const struct device *w1, ow_state_t *s);
