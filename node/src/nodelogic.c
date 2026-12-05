#include "nodelogic.h"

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

nl_time_state_t nl_time_state(bool synced, int64_t sync_s, int64_t now_s)
{
    if (!synced) {
        return NL_TIME_NONE;
    }
    int64_t age = now_s - sync_s;
    return age < NO_HUB_S ? NL_TIME_OK : age < EXPIRE_S ? NL_TIME_NO_HUB : NL_TIME_EXPIRED;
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
