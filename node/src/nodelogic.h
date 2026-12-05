// Node logic without Zephyr (host tested: test/test_logic.c).
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "rk_bthome.h"

// LiPo percent from the cell voltage in mV (README "Battery", ASSUMPTION: typical curve).
int nl_batt_pct(int mv);
// bars of the battery symbol: 0..4, one for each 25 %, rounded up
int nl_batt_bars(int pct);

typedef enum {
    NL_TIME_NONE,      // never a time reply
    NL_TIME_OK,        // last reply less than 3600 s ago
    NL_TIME_NO_HUB,    // 3600 s .. 24 h: show the time and the notice "no hub"
    NL_TIME_EXPIRED,   // more than 24 h: do not show the time
} nl_time_state_t;

nl_time_state_t nl_time_state(bool synced, int64_t sync_s, int64_t now_s);

// UTC now (ms, s) from the UTC of the last reply and the uptime (ms) at that reply and now.
// The hub sends whole seconds (truncated), thus the reply time is taken as utc_at_sync + 0.5 s.
int64_t nl_utc_ms(uint32_t utc_at_sync, int64_t uptime_at_sync_ms, int64_t uptime_now_ms);
uint32_t nl_utc_now(uint32_t utc_at_sync, int64_t uptime_at_sync_ms, int64_t uptime_now_ms);

// local time (offset from the reply, the change at next_utc) as calendar fields
void nl_local(uint32_t utc, const rk_time_t *t, struct tm *out);
