// Host test for src/nodelogic.c (battery percent, display time state). Run: tools/test_host.sh
#include <stdio.h>
#include <time.h>

#include "nodelogic.h"

static int fails;
#define CHECK(cond, ...)                                                                                       \
    do {                                                                                                       \
        if (!(cond)) {                                                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                        \
            printf(__VA_ARGS__);                                                                               \
            printf("\n");                                                                                      \
            fails++;                                                                                           \
        }                                                                                                      \
    } while (0)

int main(void)
{
    // LiPo table (README "Battery"): points and linear between them, limits outside
    CHECK(nl_batt_pct(4300) == 100, "above full: %d", nl_batt_pct(4300));
    CHECK(nl_batt_pct(4200) == 100, "full");
    CHECK(nl_batt_pct(3850) == 55, "3.85 V: %d", nl_batt_pct(3850));
    CHECK(nl_batt_pct(3730) == 20, "3.73 V: %d", nl_batt_pct(3730));
    CHECK(nl_batt_pct(3610) == 5, "3.61 V: %d", nl_batt_pct(3610));
    CHECK(nl_batt_pct(3270) == 0, "empty");
    CHECK(nl_batt_pct(3000) == 0, "below empty");
    CHECK(nl_batt_pct(3440) == 2, "3.44 V half way 0..5 %%: %d", nl_batt_pct(3440));

    // bars: one for each 25 %, rounded up
    CHECK(nl_batt_bars(0) == 0 && nl_batt_bars(1) == 1 && nl_batt_bars(25) == 1 && nl_batt_bars(26) == 2 &&
              nl_batt_bars(100) == 4,
          "bars");

    // time state: no sync, ok, notice after 3600 s, gone after 24 h
    CHECK(nl_time_state(false, 0, 100) == NL_TIME_NONE, "never synced");
    CHECK(nl_time_state(true, 100, 100 + 3599) == NL_TIME_OK, "fresh");
    CHECK(nl_time_state(true, 100, 100 + 3600) == NL_TIME_NO_HUB, "notice");
    CHECK(nl_time_state(true, 100, 100 + 86399) == NL_TIME_NO_HUB, "still shown");
    CHECK(nl_time_state(true, 100, 100 + 86400) == NL_TIME_EXPIRED, "expired");

    // local time: utc + offset, the change at next_utc (CEST start 2026-03-29 01:00 UTC)
    rk_time_t t = {.utc = 1774745000, .off_min = 60, .next_utc = 1774746000, .next_off_min = 120};
    struct tm tm;
    nl_local(1774745999, &t, &tm);
    CHECK(tm.tm_hour == 1 && tm.tm_min == 59 && tm.tm_sec == 59 && tm.tm_mday == 29 && tm.tm_mon == 2,
          "before change %02d:%02d", tm.tm_hour, tm.tm_min);
    nl_local(1774746000, &t, &tm);
    CHECK(tm.tm_hour == 3 && tm.tm_min == 0, "after change %02d:%02d", tm.tm_hour, tm.tm_min);

    // clock on the node: utc at sync + elapsed uptime
    // the hub sends whole seconds (truncated): the node takes the middle of that second
    CHECK(nl_utc_now(1774745000, 5000, 65000) == 1774745060, "elapsed");
    CHECK(nl_utc_now(1774745000, 5000, 65499) == 1774745060 && nl_utc_now(1774745000, 5000, 65500) == 1774745061,
          "half second");
    CHECK(nl_utc_ms(1774745000, 5000, 65000) == 1774745060500LL, "ms");

    printf("%s (%d failures)\n", fails ? "FAILED" : "all tests passed", fails);
    return fails ? 1 : 0;
}
