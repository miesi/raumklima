#include "nodelogic.h"

#include <stdio.h>

#define NO_HUB_S 3600       // docs/plan.md: notice after 3600 s without the primary hub
#define EXPIRE_S 86400      // ... and the time for 24 h more at most

static const struct {
    int16_t mv;
    int8_t pct;
} k_lipo[] = {
    {3270, 0},   {3610, 5},   {3690, 10},  {3710, 15},  {3730, 20},  {3750, 25},  {3770, 30},
    {3790, 35},  {3800, 40},  {3820, 45},  {3840, 50},  {3850, 55},  {3870, 60},  {3910, 65},
    {3950, 70},  {3980, 75},  {4020, 80},  {4080, 85},  {4110, 90},  {4150, 95},  {4200, 100},
};
#define N_LIPO (sizeof(k_lipo) / sizeof(k_lipo[0]))

int nl_batt_pct(int mv)
{
    if (mv <= k_lipo[0].mv) {
        return 0;
    }
    for (unsigned i = 1; i < N_LIPO; i++) {
        if (mv <= k_lipo[i].mv) {
            int dm = k_lipo[i].mv - k_lipo[i - 1].mv, dp = k_lipo[i].pct - k_lipo[i - 1].pct;
            return k_lipo[i - 1].pct + (mv - k_lipo[i - 1].mv) * dp / dm;
        }
    }
    return 100;
}

int nl_batt_bars(int pct)
{
    return pct <= 0 ? 0 : pct >= 100 ? 4 : (pct + 24) / 25;
}

nl_time_state_t nl_time_state(nl_src_t src, int64_t sync_s, int64_t now_s)
{
    if (src == NL_SRC_NONE) {
        return NL_TIME_NONE;
    }
    if (src == NL_SRC_RTC) {
        return NL_TIME_RTC;
    }
    int64_t age = now_s - sync_s;
    return age < NO_HUB_S ? NL_TIME_OK : age < EXPIRE_S ? NL_TIME_NO_HUB : NL_TIME_EXPIRED;
}

bool nl_rtc_read_due(nl_src_t src, int64_t sync_s, int64_t now_s)
{
    return src == NL_SRC_NONE || now_s - sync_s >= NO_HUB_S;
}

bool nl_rtc_write_due(bool written, int64_t written_s, int64_t now_s)
{
    return !written || now_s - written_s >= NO_HUB_S;
}

// days since 1970-01-01 of a date (proleptic Gregorian; H. Hinnant, "days_from_civil")
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

int64_t nl_utc_from_tm(const struct tm *t)
{
    int64_t days = days_from_civil(t->tm_year + 1900, (unsigned)t->tm_mon + 1, (unsigned)t->tm_mday);
    return days * 86400 + t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec;
}

void nl_utc_to_tm(uint32_t utc, struct tm *out)
{
    time_t t = (time_t)utc;
    gmtime_r(&t, out);
}

bool nl_utc_valid(int64_t utc)
{
    return utc >= 1767225600 && utc <= 4102444799LL;   // 2026-01-01 .. 2099-12-31
}

int64_t nl_utc_ms(uint32_t utc_at_sync, int64_t uptime_at_sync_ms, int64_t uptime_now_ms)
{
    return (int64_t)utc_at_sync * 1000 + 500 + (uptime_now_ms - uptime_at_sync_ms);
}

uint32_t nl_utc_now(uint32_t utc_at_sync, int64_t uptime_at_sync_ms, int64_t uptime_now_ms)
{
    return (uint32_t)(nl_utc_ms(utc_at_sync, uptime_at_sync_ms, uptime_now_ms) / 1000);
}

void nl_local(uint32_t utc, const rk_time_t *t, struct tm *out)
{
    time_t l = (time_t)utc + (time_t)rk_time_offset_at(t, utc) * 60;
    gmtime_r(&l, out);
}

double nl_count_clamp(double v, double hi)
{
    if (!(v > 0)) {   // also NaN
        return 0;
    }
    return v > hi ? hi : v;
}

bool nl_bsec_fresh(int64_t at_ms, int64_t now_ms, int period_s)
{
    return at_ms >= 0 && now_ms - at_ms <= (2LL * period_s + 10) * 1000;
}

bool nl_air_plausible(float t, float rh, bool has_press, float p_hpa)
{
    // written so that NaN fails each comparison
    if (!(t >= -40.0f && t <= 85.0f) || !(rh >= 0.0f && rh <= 100.0f)) {
        return false;
    }
    return !has_press || (p_hpa >= 300.0f && p_hpa <= 1100.0f);
}

int nl_reset_code(uint32_t cause)
{
    // Zephyr include/zephyr/drivers/hwinfo.h: RESET_PIN BIT(0), RESET_SOFTWARE BIT(1),
    // RESET_BROWNOUT BIT(2), RESET_POR BIT(3), RESET_WATCHDOG BIT(4), RESET_DEBUG BIT(5),
    // RESET_LOW_POWER_WAKE BIT(7), RESET_CPU_LOCKUP BIT(8)
    static const struct {
        uint32_t bit;
        int code;
    } order[] = {{1u << 4, RK_RESET_WATCHDOG}, {1u << 8, RK_RESET_LOCKUP}, {1u << 1, RK_RESET_SOFTWARE},
                 {1u << 5, RK_RESET_DEBUG},    {1u << 0, RK_RESET_PIN},    {1u << 7, RK_RESET_WAKEUP}};
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        if (cause & order[i].bit) {
            return order[i].code;
        }
    }
    cause &= ~((1u << 2) | (1u << 3));   // brownout, power-on
    return cause ? RK_RESET_OTHER : RK_RESET_POWER_ON;
}

bool nl_bsec_save_due(int accuracy, int saved_accuracy, int64_t since_save_ms, int64_t period_ms)
{
    if (accuracy >= 0 && accuracy <= 3 && accuracy > saved_accuracy) {
        return true;
    }
    return since_save_ms > period_ms;
}

bool nl_hour_due(int64_t last_ms, int64_t now_ms)
{
    return now_ms - last_ms >= 3600LL * 1000;
}

const char *nl_epd_result(const nl_epd_meas_t *m)
{
    const int64_t *r = m->refresh_us;
    if (m->pull_up == 1 && m->pull_down == 0) {
        return "busy_open";
    }
    if (m->reset_us == NL_EPD_TIMEOUT || m->swreset_us == NL_EPD_TIMEOUT ||
        m->power_us == NL_EPD_TIMEOUT || r[0] == NL_EPD_TIMEOUT ||
        r[1] == NL_EPD_TIMEOUT) {
        return "busy_stuck";
    }
    if (m->reset_us == 0 && m->swreset_us == 0 && r[0] == 0 && r[1] == 0) {
        return "no_answer";
    }
    if (m->reset_us == 0) {
        return "no_reset";
    }
    if (m->swreset_us == 0) {
        return "no_command";
    }
    if (m->power_us >= NL_EPD_POWER_MAX_US) {
        return "no_data";
    }
    if (r[0] < NL_EPD_REFRESH_MIN_US || r[1] < NL_EPD_REFRESH_MIN_US) {
        return "no_refresh";
    }
    return "ok";
}

void nl_iaq_text(char *s, size_t len, float iaq, int accuracy)
{
    if (accuracy <= 0) {
        snprintf(s, len, "IAQ -- (0/3)");
    } else {
        snprintf(s, len, "IAQ %.0f (%d/3)", (double)iaq, accuracy);
    }
}
