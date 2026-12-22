#pragma once
// Display of the node: e-paper (SSD16xx) or Sharp memory display (README "Display").
#include <stdbool.h>
#include <stdint.h>

#include "nodelogic.h"
#include "rk_bthome.h"

#define DISP_OW_MAX 3

typedef struct {
    int batt_pct;              // -1: no battery
    bool air_ok;               // one air sensor: temperature and humidity
    float t, rh;
    bool p_ok;
    float p_hpa;
    bool lux_ok;               // BH1750
    float lux;
    bool iaq_ok;               // BSEC result
    float iaq;
    int iaq_acc;               // 0..3
    int n_ow;
    bool ow_ok[DISP_OW_MAX];
    float ow_t[DISP_OW_MAX];
    nl_src_t src;              // source of the time: none, hub, PCF8563
    uint32_t utc_at_sync;      // UTC of the last time reply or PCF8563 read
    int64_t uptime_at_sync_ms;
    rk_time_t tz;
    bool two_hubs;             // replies from 2 hub addresses in one scan
} disp_data_t;

// starts the display thread; returns a negative error if the display is not ready
int display_start(bool seconds);
void display_set_seconds(bool seconds);
// new values: copied, the display shows them at once
void display_update(const disp_data_t *d);
// e-paper refreshes since the start, duration of the last ones (-1: none)
void display_stats(uint32_t *full, uint32_t *partial, int64_t *full_ms, int64_t *partial_ms);
// stop or restart the redraw (src/lcdtest.c)
void display_hold(bool hold);
// n partial refreshes of the current picture with a small square that changes (test for ghost
// images and faded text)
void display_test_partial(int n);
