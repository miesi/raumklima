// Node logic without Zephyr (host tested: test/test_logic.c).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "rk_bthome.h"

// LiPo percent from the cell voltage in mV (README "Battery", ASSUMPTION: typical curve).
int nl_batt_pct(int mv);
// bars of the battery symbol: 0..4, one for each 25 %, rounded up
int nl_batt_bars(int pct);

// source of the shown time (README "Real-time clock")
typedef enum {
    NL_SRC_NONE,       // no time
    NL_SRC_HUB,        // time reply of the hub
    NL_SRC_RTC,        // PCF8563
} nl_src_t;

typedef enum {
    NL_TIME_NONE,      // never a time reply
    NL_TIME_OK,        // last reply less than 3600 s ago
    NL_TIME_NO_HUB,    // 3600 s .. 24 h: show the time and the notice "no hub"
    NL_TIME_EXPIRED,   // more than 24 h: do not show the time
    NL_TIME_RTC,       // time from the PCF8563: show it with the notice "RTC", it does not expire
} nl_time_state_t;

// sync_s: uptime (s) of the last time reply or of the last read of the PCF8563
nl_time_state_t nl_time_state(nl_src_t src, int64_t sync_s, int64_t now_s);

// read the PCF8563: no time yet, or the last time (hub or PCF8563) is 3600 s old
bool nl_rtc_read_due(nl_src_t src, int64_t sync_s, int64_t now_s);
// write the time of the hub into the PCF8563: first reply after the start, then once per hour
bool nl_rtc_write_due(bool written, int64_t written_s, int64_t now_s);

// calendar fields (UTC, tm_year = year - 1900) to seconds since 1970 and back
int64_t nl_utc_from_tm(const struct tm *t);
void nl_utc_to_tm(uint32_t utc, struct tm *out);
// plausible time of the PCF8563 (not the reset value): 2026-01-01 .. 2099
bool nl_utc_valid(int64_t utc);

// UTC now (ms, s) from the UTC of the last reply and the uptime (ms) at that reply and now.
// The hub sends whole seconds (truncated), thus the reply time is taken as utc_at_sync + 0.5 s.
int64_t nl_utc_ms(uint32_t utc_at_sync, int64_t uptime_at_sync_ms, int64_t uptime_now_ms);
uint32_t nl_utc_now(uint32_t utc_at_sync, int64_t uptime_at_sync_ms, int64_t uptime_now_ms);

// local time (offset from the reply, the change at next_utc) as calendar fields
void nl_local(uint32_t utc, const rk_time_t *t, struct tm *out);

// BSEC values in count objects (../protocol/README.md "BSEC values"): the highest values
// below the "no value" marker
#define NL_COUNT16_MAX 32766.0
#define NL_COUNT32_MAX 4294967294.0
// v limited to 0..hi; NaN gives 0
double nl_count_clamp(double v, double hi);
// a BSEC result (uptime at_ms, -1: none) is fresh for 2 sample periods + 10 s
bool nl_bsec_fresh(int64_t at_ms, int64_t now_ms, int period_s);
// plausible values of an air sensor (limits of the BME280/BME680/SHT4x operating range, and
// 300..1100 hPa): a wrong chip at the address of a driver gives values outside them
bool nl_air_plausible(float t, float rh, bool has_press, float p_hpa);
// code of the reset cause (../protocol/README.md "Node status", RK_RESET_*) from the Zephyr
// hwinfo RESET_* bits; more than one bit: the first of watchdog, lockup, software, debugger,
// pin, wake-up, other
int nl_reset_code(uint32_t cause);
// save the BSEC state: the accuracy went up (255 = no accuracy), or more than period_ms since
// the last save
bool nl_bsec_save_due(int accuracy, int saved_accuracy, int64_t since_save_ms, int64_t period_ms);
// one hour or more since last_ms (wear counters, README "Node status and wear counters")
bool nl_hour_due(int64_t last_ms, int64_t now_ms);

// e-paper test (README "Display test"): time that BUSY was high, 0 = never high
#define NL_EPD_TIMEOUT (-1)          // BUSY was high for the full time limit
#define NL_EPD_REFRESH_MIN_US 200000
#define NL_EPD_POWER_MAX_US 1000000
typedef struct {
    int pull_up, pull_down;          // BUSY level with the internal pull resistor
    int64_t reset_us, swreset_us;    // after the pulse on RST, after 0x12
    int64_t power_us;                // after 0x22 0xc0, 0x20: short if the data byte arrives
    int64_t refresh_us[2];           // black, white
} nl_epd_meas_t;
// name of the result
const char *nl_epd_result(const nl_epd_meas_t *m);

// "IAQ 57 (1/3)": value and accuracy. Accuracy 0 (run-in): "--", because the value has no meaning
void nl_iaq_text(char *s, size_t len, float iaq, int accuracy);
