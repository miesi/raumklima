// Host test for src/nodelogic.c (battery percent, display time state). Run: tools/test_host.sh
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "fb.h"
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
    CHECK(nl_time_state(NL_SRC_NONE, 0, 100) == NL_TIME_NONE, "never synced");
    CHECK(nl_time_state(NL_SRC_HUB, 100, 100 + 3599) == NL_TIME_OK, "fresh");
    CHECK(nl_time_state(NL_SRC_HUB, 100, 100 + 3600) == NL_TIME_NO_HUB, "notice");
    CHECK(nl_time_state(NL_SRC_HUB, 100, 100 + 86399) == NL_TIME_NO_HUB, "still shown");
    CHECK(nl_time_state(NL_SRC_HUB, 100, 100 + 86400) == NL_TIME_EXPIRED, "expired");
    // time from the PCF8563 (README "Real-time clock"): shown with "RTC", it does not expire
    CHECK(nl_time_state(NL_SRC_RTC, 100, 100 + 200000) == NL_TIME_RTC, "rtc");

    // read the PCF8563: at start (no time), and when the last time is 3600 s old
    CHECK(nl_rtc_read_due(NL_SRC_NONE, 0, 5), "read at start");
    CHECK(!nl_rtc_read_due(NL_SRC_HUB, 100, 100 + 3599), "hub fresh: no read");
    CHECK(nl_rtc_read_due(NL_SRC_HUB, 100, 100 + 3600), "hub old: read");
    CHECK(!nl_rtc_read_due(NL_SRC_RTC, 100, 100 + 3599) && nl_rtc_read_due(NL_SRC_RTC, 100, 100 + 3600),
          "rtc: read again each hour");
    // write the PCF8563: first reply after the start, then at most once per hour
    CHECK(nl_rtc_write_due(false, 0, 10), "first write");
    CHECK(!nl_rtc_write_due(true, 10, 10 + 3599) && nl_rtc_write_due(true, 10, 10 + 3600), "once per hour");

    // calendar fields (UTC) to seconds and back, for the PCF8563 (years 2000..2099)
    struct tm c = {.tm_year = 126, .tm_mon = 11, .tm_mday = 16, .tm_hour = 21};
    CHECK(nl_utc_from_tm(&c) == 1797454800, "2026-12-16 21:00 %lld", (long long)nl_utc_from_tm(&c));
    struct tm c0 = {.tm_year = 100, .tm_mon = 0, .tm_mday = 1};
    CHECK(nl_utc_from_tm(&c0) == 946684800, "2000-01-01");
    struct tm c1 = {.tm_year = 199, .tm_mon = 11, .tm_mday = 31, .tm_hour = 23, .tm_min = 59, .tm_sec = 59};
    CHECK(nl_utc_from_tm(&c1) == 4102444799LL, "2099-12-31");
    struct tm back;
    nl_utc_to_tm(1797454800, &back);
    CHECK(back.tm_year == 126 && back.tm_mon == 11 && back.tm_mday == 16 && back.tm_hour == 21 && back.tm_min == 0,
          "back %d-%d-%d %d", back.tm_year, back.tm_mon, back.tm_mday, back.tm_hour);
    CHECK(nl_utc_valid(1797454800) && !nl_utc_valid(946684800), "plausible: 2026 yes, 2000 no");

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

    // framebuffer: LSB = left pixel, 1 = white (ls0xx format)
    uint8_t buf[16 / 8 * 4];
    fb_t f = {buf, 16, 4, FB_ROWS_LSB_WHITE1};
    fb_clear(&f);
    CHECK(buf[0] == 0xFF && buf[7] == 0xFF, "clear white");
    fb_px(&f, 0, 0, true);
    fb_px(&f, 9, 1, true);
    CHECK(buf[0] == 0xFE && buf[3] == 0xFD, "pixels %02x %02x", buf[0], buf[3]);
    fb_px(&f, 16, 0, true);   // outside
    fb_px(&f, -1, 0, true);
    CHECK(buf[1] == 0xFF, "outside");
    // font 2x8 "MONO_VPACKED": column 0 = top pixel only, column 1 = pixel 7 only
    static uint8_t font_data[95 * 2];
    font_data[('A' - 32) * 2 + 0] = 0x01;
    font_data[('A' - 32) * 2 + 1] = 0x80;
    uint8_t b2[8 / 8 * 8];
    fb_t g = {b2, 8, 8, FB_ROWS_LSB_WHITE1};
    fb_font_t ft = {font_data, 2, 8};
    fb_clear(&g);
    CHECK(fb_text(&g, &ft, 1, 0, "A") == 3, "end x");
    CHECK(fb_get(&g, 1, 0) && fb_get(&g, 2, 7) && !fb_get(&g, 1, 7) && !fb_get(&g, 2, 0), "glyph pixels");
    // scale 2: each font pixel is 2 x 2
    uint8_t b3[8 / 8 * 16];
    fb_t g2 = {b3, 8, 16, FB_ROWS_LSB_WHITE1};
    fb_clear(&g2);
    CHECK(fb_text_scaled(&g2, &ft, 0, 0, "A", 2) == 4, "scaled end x");
    CHECK(fb_get(&g2, 0, 0) && fb_get(&g2, 1, 1) && !fb_get(&g2, 0, 2) && fb_get(&g2, 2, 14) && fb_get(&g2, 3, 15),
          "scaled pixels");

    // SSD16xx format: 8 pixels on top of each other in one byte, bit 7 = top, 1 = white (panel, 2026-12-22)
    uint8_t vb[16 * 16 / 8];
    fb_t v = {vb, 16, 16, FB_VTILED_MSB_WHITE1};
    CHECK(fb_size(&v) == 32, "size %d", fb_size(&v));
    fb_clear(&v);
    CHECK(vb[0] == 0xff && vb[31] == 0xff, "clear: 1 = white");
    fb_px(&v, 0, 0, true);    // byte 0, bit 7
    fb_px(&v, 3, 9, true);    // byte (9 / 8) * 16 + 3 = 19, bit 7 - 1 = 6
    fb_px(&v, 15, 7, true);   // byte 15, bit 0
    CHECK(vb[0] == 0x7f && vb[19] == 0xbf && vb[15] == 0xfe, "vtiled %02x %02x %02x", vb[0], vb[19], vb[15]);
    CHECK(fb_get(&v, 3, 9) && !fb_get(&v, 3, 8), "vtiled get");
    fb_px(&v, 3, 9, false);
    CHECK(vb[19] == 0xff, "vtiled white");
    CHECK(fb_size(&f) == 8, "rows size");

    // BSEC values into count objects (protocol/README.md "BME680 with BSEC")
    CHECK(nl_count_clamp(57.4, 32766) == 57.4, "clamp in range");
    CHECK(nl_count_clamp(-3.0, 32766) == 0, "clamp negative");
    CHECK(nl_count_clamp(40000.0, 32766) == 32766, "clamp high");
    CHECK(nl_count_clamp(0.0 / 0.0, 32766) == 0, "clamp NaN");
    uint8_t ob[8];
    CHECK(rk_bthome_put(ob, sizeof(ob), RK_OBJ_COUNT16, nl_count_clamp(1e9, NL_COUNT16_MAX), true) == 3,
          "count16 highest value is encoded");
    CHECK(rk_bthome_put(ob, sizeof(ob), RK_OBJ_COUNT32, nl_count_clamp(1e12, NL_COUNT32_MAX), true) == 5,
          "count32 highest value is encoded");
    // plausible air values: a BME690 read by the Zephyr BME680 driver gave 3554.54 hPa (2026-12-20)
    CHECK(nl_air_plausible(22.0f, 50.0f, true, 981.0f), "normal");
    CHECK(!nl_air_plausible(19.54f, 58.22f, true, 3554.54f), "BME690 with the BME680 driver");
    CHECK(nl_air_plausible(19.54f, 58.22f, false, 3554.54f), "no pressure sensor: pressure ignored");
    CHECK(!nl_air_plausible(-41.0f, 50.0f, false, 0), "too cold");
    CHECK(!nl_air_plausible(86.0f, 50.0f, false, 0), "too hot");
    CHECK(nl_air_plausible(22.0f, 0.0f, false, 0) && nl_air_plausible(22.0f, 100.0f, false, 0), "humidity limits");
    CHECK(!nl_air_plausible(22.0f, 100.5f, false, 0) && !nl_air_plausible(22.0f, -0.5f, false, 0), "humidity out");
    CHECK(!nl_air_plausible(22.0f, 50.0f, true, 299.0f) && !nl_air_plausible(22.0f, 50.0f, true, 1101.0f), "pressure out");
    CHECK(!nl_air_plausible(0.0f / 0.0f, 50.0f, false, 0), "NaN");
    // a BSEC result is fresh for 2 periods + 10 s
    CHECK(!nl_bsec_fresh(-1, 1000, 300), "no result");
    CHECK(nl_bsec_fresh(1000, 1000 + 610000, 300), "ULP 610 s");
    CHECK(!nl_bsec_fresh(1000, 1000 + 610001, 300), "ULP old");
    CHECK(nl_bsec_fresh(0, 16000, 3) && !nl_bsec_fresh(0, 16001, 3), "LP");

    // reset cause (../protocol/README.md "Node status"): Zephyr RESET_* bits -> protocol code
    CHECK(nl_reset_code(0) == RK_RESET_POWER_ON, "no bit");
    CHECK(nl_reset_code(1u << 0) == RK_RESET_PIN, "pin");
    CHECK(nl_reset_code(1u << 1) == RK_RESET_SOFTWARE, "software");
    CHECK(nl_reset_code(1u << 4) == RK_RESET_WATCHDOG, "watchdog");
    CHECK(nl_reset_code(1u << 8) == RK_RESET_LOCKUP, "lockup");
    CHECK(nl_reset_code(1u << 5) == RK_RESET_DEBUG, "debug");
    CHECK(nl_reset_code(1u << 7) == RK_RESET_WAKEUP, "low power wake");
    CHECK(nl_reset_code(1u << 11) == RK_RESET_OTHER, "clock");
    CHECK(nl_reset_code(1u << 2) == RK_RESET_POWER_ON && nl_reset_code(1u << 3) == RK_RESET_POWER_ON,
          "brownout and POR bits");
    // more than one: watchdog, lockup, software, debugger, pin, wake-up, other
    CHECK(nl_reset_code((1u << 0) | (1u << 1) | (1u << 4)) == RK_RESET_WATCHDOG, "watchdog first");
    CHECK(nl_reset_code((1u << 0) | (1u << 1) | (1u << 5)) == RK_RESET_SOFTWARE, "software before debug");
    CHECK(nl_reset_code((1u << 0) | (1u << 5)) == RK_RESET_DEBUG, "debug before pin");
    CHECK(nl_reset_code((1u << 0) | (1u << 11)) == RK_RESET_PIN, "pin before other");

    // BSEC state save (README "BSEC"): each 4 h, or when the accuracy goes up
    const int64_t h4 = 4LL * 3600 * 1000;
    CHECK(!nl_bsec_save_due(1, 1, 1000, h4), "same accuracy");
    CHECK(nl_bsec_save_due(2, 1, 1000, h4), "accuracy up");
    CHECK(!nl_bsec_save_due(1, 2, 1000, h4), "accuracy down");
    CHECK(nl_bsec_save_due(1, 1, h4 + 1, h4) && !nl_bsec_save_due(1, 1, h4, h4), "4 h");
    CHECK(!nl_bsec_save_due(255, 1, 1000, h4), "no accuracy (no value)");

    // hourly save of the wear counters
    CHECK(!nl_hour_due(0, 3599999) && nl_hour_due(0, 3600000), "hour");

    // IAQ line of the display (README "Display"): 20 characters maximum
    char iq[21];
    nl_iaq_text(iq, sizeof(iq), 0.0f, 0);
    CHECK(strcmp(iq, "IAQ -- (0/3)") == 0, "run-in: no value: %s", iq);
    nl_iaq_text(iq, sizeof(iq), 56.6f, 1);
    CHECK(strcmp(iq, "IAQ 57 (1/3)") == 0, "accuracy 1: %s", iq);
    nl_iaq_text(iq, sizeof(iq), 500.0f, 3);
    CHECK(strcmp(iq, "IAQ 500 (3/3)") == 0, "highest value: %s", iq);

    // result of the e-paper test (README "Display test"); values measured 2026-12-22 on an ESP32
    const nl_epd_meas_t good = {.reset_us = 333, .swreset_us = 1785, .power_us = 80000,
                                .refresh_us = {3466000, 3476000}};
    nl_epd_meas_t e = good;
    CHECK(strcmp(nl_epd_result(&e), "ok") == 0, "epd ok");
    e.pull_up = 1;
    CHECK(strcmp(nl_epd_result(&e), "busy_open") == 0, "epd open line");
    e.pull_down = 1;
    CHECK(strcmp(nl_epd_result(&e), "ok") == 0, "epd line driven high at the start");
    e = good;
    e.reset_us = NL_EPD_TIMEOUT;
    CHECK(strcmp(nl_epd_result(&e), "busy_stuck") == 0, "epd stuck after reset");
    e = good;
    e.refresh_us[1] = NL_EPD_TIMEOUT;
    CHECK(strcmp(nl_epd_result(&e), "busy_stuck") == 0, "epd stuck in refresh");
    e = (nl_epd_meas_t){0};
    CHECK(strcmp(nl_epd_result(&e), "no_answer") == 0, "epd no answer");
    e = good;
    e.reset_us = 0;
    CHECK(strcmp(nl_epd_result(&e), "no_reset") == 0, "epd RST line");
    e = (nl_epd_meas_t){.reset_us = 333};
    CHECK(strcmp(nl_epd_result(&e), "no_command") == 0, "epd SPI lines");
    e = good;
    e.power_us = 3466000;
    CHECK(strcmp(nl_epd_result(&e), "no_data") == 0, "epd DC line");
    e = good;
    e.refresh_us[0] = 20000;
    CHECK(strcmp(nl_epd_result(&e), "no_refresh") == 0, "epd short refresh");

    printf("%s (%d failures)\n", fails ? "FAILED" : "all tests passed", fails);
    return fails ? 1 : 0;
}
