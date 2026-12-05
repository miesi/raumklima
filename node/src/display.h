#pragma once
// Sharp memory display, 144 x 168 (README "Display").
#include <stdbool.h>
#include <stdint.h>

#include "rk_bthome.h"

#define DISP_OW_MAX 3

typedef struct {
    int batt_pct;              // -1: no battery
    bool air_ok;               // one air sensor: temperature and humidity
    float t, rh;
    bool p_ok;
    float p_hpa;
    int n_ow;
    bool ow_ok[DISP_OW_MAX];
    float ow_t[DISP_OW_MAX];
    bool synced;               // a time reply was received
    uint32_t utc_at_sync;
    int64_t uptime_at_sync_ms;
    rk_time_t tz;
    bool two_hubs;             // replies from 2 hub addresses in one scan
} disp_data_t;

// starts the display thread; returns a negative error if the display is not ready
int display_start(bool seconds);
void display_set_seconds(bool seconds);
// new values: copied, the display shows them at once
void display_update(const disp_data_t *d);
// stop or restart the redraw (src/lcdtest.c)
void display_hold(bool hold);
