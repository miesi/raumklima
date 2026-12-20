// Host test for nodes_logic.c. Run: tools/test_host.sh
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

#include "nodes_logic.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    char k[48];
    nodes_metric_t m[16];
    // layout SHT4x + BME280 + BME680 + 2 DS18B20 (0x27), the second DS18B20 without a value
    rk_obj_t a[] = {
        {RK_OBJ_TEMPERATURE, 0, true, 21.0}, {RK_OBJ_TEMPERATURE, 1, true, 21.5}, {RK_OBJ_TEMPERATURE, 2, true, 22.0},
        {RK_OBJ_TEMPERATURE, 3, true, 5.0},  {RK_OBJ_TEMPERATURE, 4, false, 0},
        {RK_OBJ_HUMIDITY, 0, true, 50.0},    {RK_OBJ_HUMIDITY, 1, true, 51.0},    {RK_OBJ_HUMIDITY, 2, true, 52.0},
        {RK_OBJ_PRESSURE, 0, true, 1013.0},  {RK_OBJ_PRESSURE, 1, true, 1012.5},
        {RK_OBJ_LAYOUT, 0, true, 0x27},
    };
    int n = nodes_metrics("balkon", a, 11, m, 16);
    CHECK(n == 9, "count %d", n);
    const char *want[] = {"balkon.temperature_c", "balkon_bme280.temperature_c", "balkon_bme680.temperature_c",
                          "balkon_ow1.temperature_c", "balkon.humidity_pct", "balkon_bme280.humidity_pct",
                          "balkon_bme680.humidity_pct", "balkon_bme280.pressure_hpa", "balkon_bme680.pressure_hpa"};
    for (int i = 0; i < 9 && i < n; i++) {
        CHECK(strcmp(m[i].key, want[i]) == 0, "%d: %s", i, m[i].key);
    }
    CHECK(n >= 9 && m[3].value == 5.0f && m[8].value == 1012.5f, "values");
    // layout without SHT4x: BME280 only, 1 DS18B20 (0x12)
    rk_obj_t b[] = {{RK_OBJ_TEMPERATURE, 0, true, 20.0}, {RK_OBJ_TEMPERATURE, 1, true, 4.0},
                    {RK_OBJ_HUMIDITY, 0, true, 40.0},    {RK_OBJ_PRESSURE, 0, true, 990.0},
                    {RK_OBJ_LAYOUT, 0, true, 0x12}};
    n = nodes_metrics("x", b, 5, m, 16);
    CHECK(n == 4 && strcmp(m[0].key, "x_bme280.temperature_c") == 0 && strcmp(m[1].key, "x_ow1.temperature_c") == 0 &&
              strcmp(m[2].key, "x_bme280.humidity_pct") == 0 && strcmp(m[3].key, "x_bme280.pressure_hpa") == 0,
          "layout 0x12: %d %s", n, n > 0 ? m[0].key : "");
    // battery node: battery, voltage, moisture
    rk_obj_t c[] = {{RK_OBJ_BATTERY, 0, true, 90}, {RK_OBJ_TEMPERATURE, 0, true, 3.0}, {RK_OBJ_HUMIDITY, 0, true, 80},
                    {RK_OBJ_VOLTAGE, 0, true, 3.2}, {RK_OBJ_MOISTURE, 0, true, 33}, {RK_OBJ_LAYOUT, 0, true, 0xC1}};
    n = nodes_metrics("aussen", c, 6, m, 16);
    CHECK(n == 5 && strcmp(m[0].key, "aussen.battery_pct") == 0 && strcmp(m[3].key, "aussen.voltage_v") == 0 &&
              strcmp(m[4].key, "aussen.moisture_pct") == 0, "battery node");
    // objects that do not agree with the layout: refused
    rk_obj_t d[] = {{RK_OBJ_TEMPERATURE, 0, true, 21.0}, {RK_OBJ_TEMPERATURE, 1, true, 21.5}, {RK_OBJ_LAYOUT, 0, true, 0x01}};
    CHECK(nodes_metrics("x", d, 3, m, 16) == -1, "too many temperatures");
    rk_obj_t e2[] = {{RK_OBJ_PRESSURE, 0, true, 1000.0}, {RK_OBJ_LAYOUT, 0, true, 0x01}};
    CHECK(nodes_metrics("x", e2, 2, m, 16) == -1, "pressure without BME");
    // no layout object (node firmware before 2026-12-05): SHT4x + the other temperatures are DS18B20
    rk_obj_t f[] = {{RK_OBJ_TEMPERATURE, 0, true, 21.0}, {RK_OBJ_TEMPERATURE, 1, true, 20.0}, {RK_OBJ_HUMIDITY, 0, true, 50}};
    n = nodes_metrics("x", f, 3, m, 16);
    CHECK(n == 3 && strcmp(m[1].key, "x_ow1.temperature_c") == 0, "no layout: %d", n);
    // logger HAT: SHT4x, BH1750 (bit 8), battery
    rk_obj_t g[] = {{RK_OBJ_BATTERY, 0, true, 70}, {RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 50},
                    {RK_OBJ_ILLUMINANCE, 0, true, 321.5}, {RK_OBJ_VOLTAGE, 0, true, 3.9},
                    {RK_OBJ_LAYOUT, 0, true, 0x141}};
    n = nodes_metrics("bad", g, 6, m, 16);
    CHECK(n == 5 && strcmp(m[3].key, "bad.illuminance_lx") == 0 && m[3].value == 321.5f, "BH1750: %d %s", n,
          n > 3 ? m[3].key : "");
    rk_obj_t g2[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_ILLUMINANCE, 0, true, 5}, {RK_OBJ_LAYOUT, 0, true, 0x01}};
    CHECK(nodes_metrics("x", g2, 3, m, 16) == -1, "illuminance without bit 8");
    // BME680 with BSEC (bit 9): accuracy (state), IAQ, static IAQ, CO2 eq., TVOC eq., gas
    rk_obj_t h[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 47},
                    {RK_OBJ_PRESSURE, 0, true, 981.5},   {RK_OBJ_COUNT8, 0, true, 1},
                    {RK_OBJ_COUNT16, 0, true, 57},       {RK_OBJ_COUNT16, 1, true, 61},
                    {RK_OBJ_COUNT16, 2, true, 612},      {RK_OBJ_COUNT16, 3, false, 0},
                    {RK_OBJ_COUNT32, 0, true, 123456},   {RK_OBJ_LAYOUT, 0, true, 0x204}};
    n = nodes_metrics("bad", h, 10, m, 16);
    const char *want_h[] = {"bad_bme680.temperature_c", "bad_bme680.humidity_pct", "bad_bme680.pressure_hpa",
                            "bad_bme680.iaq_accuracy",  "bad_bme680.iaq",          "bad_bme680.static_iaq",
                            "bad_bme680.co2eq_ppm",     "bad_bme680.gas_ohm"};
    CHECK(n == 8, "bsec count %d", n);
    for (int i = 0; i < 8 && i < n; i++) {
        CHECK(strcmp(m[i].key, want_h[i]) == 0, "bsec %d: %s", i, m[i].key);
        CHECK(m[i].state == (i == 3), "bsec state %d", i);
    }
    CHECK(n == 8 && m[6].value == 612.0f && m[7].value == 123456.0f, "bsec values");
    // breath VOC eq. is the 4th count16, in 0.01 ppm
    h[7].valid = true;
    h[7].value = 345;
    n = nodes_metrics("bad", h, 10, m, 16);
    CHECK(n == 9 && strcmp(m[7].key, "bad_bme680.bvoc_ppm") == 0 && m[7].value > 3.449f && m[7].value < 3.451f,
          "bvoc %d %s %f", n, n > 7 ? m[7].key : "", n > 7 ? (double)m[7].value : 0.0);
    // BSEC objects without bit 9, or with a count16 missing: refused
    h[9].value = 0x04;
    CHECK(nodes_metrics("x", h, 10, m, 16) == -1, "bsec objects without bit 9");
    h[9].value = 0x204;
    rk_obj_t h2[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 47},
                     {RK_OBJ_PRESSURE, 0, true, 981.5},   {RK_OBJ_COUNT8, 0, true, 1},
                     {RK_OBJ_COUNT16, 0, true, 57},       {RK_OBJ_COUNT32, 0, true, 1},
                     {RK_OBJ_LAYOUT, 0, true, 0x204}};
    CHECK(nodes_metrics("x", h2, 7, m, 16) == -1, "bit 9 with one count16");
    // bit 9 needs the BME680 (bit 2)
    rk_obj_t h3[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 47}, {RK_OBJ_COUNT8, 0, true, 1},
                     {RK_OBJ_LAYOUT, 0, true, 0x201}};
    CHECK(nodes_metrics("x", h3, 4, m, 16) == -1, "bit 9 without bit 2");
    // BME690 (bit 10) with BSEC: suffix _bme690, the 4th count16 is the TVOC equivalent in ppb
    rk_obj_t j[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 47},
                    {RK_OBJ_PRESSURE, 0, true, 981.5},   {RK_OBJ_COUNT8, 0, true, 2},
                    {RK_OBJ_COUNT16, 0, true, 57},       {RK_OBJ_COUNT16, 1, true, 61},
                    {RK_OBJ_COUNT16, 2, true, 612},      {RK_OBJ_COUNT16, 3, true, 345},
                    {RK_OBJ_COUNT32, 0, true, 123456},   {RK_OBJ_LAYOUT, 0, true, 0x600}};
    n = nodes_metrics("bad", j, 10, m, 16);
    const char *want_j[] = {"bad_bme690.temperature_c", "bad_bme690.humidity_pct", "bad_bme690.pressure_hpa",
                            "bad_bme690.iaq_accuracy",  "bad_bme690.iaq",          "bad_bme690.static_iaq",
                            "bad_bme690.co2eq_ppm",     "bad_bme690.tvoc_ppb",     "bad_bme690.gas_ohm"};
    CHECK(n == 9, "bme690 count %d", n);
    for (int i = 0; i < 9 && i < n; i++) {
        CHECK(strcmp(m[i].key, want_j[i]) == 0, "bme690 %d: %s", i, m[i].key);
    }
    CHECK(n == 9 && m[7].value == 345.0f, "tvoc value");
    // BME680 and BME690 on one node: positions BME680, then BME690; BSEC on the BME690
    rk_obj_t j2[] = {{RK_OBJ_TEMPERATURE, 0, true, 21.0}, {RK_OBJ_TEMPERATURE, 1, true, 22.0},
                     {RK_OBJ_HUMIDITY, 0, true, 40},      {RK_OBJ_HUMIDITY, 1, true, 47},
                     {RK_OBJ_PRESSURE, 0, true, 980.0},   {RK_OBJ_PRESSURE, 1, true, 981.5},
                     {RK_OBJ_COUNT8, 0, true, 2},         {RK_OBJ_COUNT16, 0, true, 57},
                     {RK_OBJ_COUNT16, 1, true, 61},       {RK_OBJ_COUNT16, 2, true, 612},
                     {RK_OBJ_COUNT16, 3, false, 0},       {RK_OBJ_COUNT32, 0, true, 1},
                     {RK_OBJ_LAYOUT, 0, true, 0x604}};
    n = nodes_metrics("x", j2, 13, m, 16);
    CHECK(n == 11 && strcmp(m[0].key, "x_bme680.temperature_c") == 0 && strcmp(m[1].key, "x_bme690.temperature_c") == 0 &&
              strcmp(m[6].key, "x_bme690.iaq_accuracy") == 0,
          "bme680 + bme690: %d %s", n, n > 6 ? m[6].key : "");
    // node status (bit 11) and wear (bit 12) after BSEC: count8 accuracy, reset cause;
    // count32 gas, uptime, display full, display partial, NVM writes - all states
    rk_obj_t w[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 47},
                    {RK_OBJ_PRESSURE, 0, true, 981.5},   {RK_OBJ_COUNT8, 0, true, 1},
                    {RK_OBJ_COUNT8, 1, true, 2},         {RK_OBJ_COUNT16, 0, true, 57},
                    {RK_OBJ_COUNT16, 1, true, 61},       {RK_OBJ_COUNT16, 2, true, 612},
                    {RK_OBJ_COUNT16, 3, false, 0},       {RK_OBJ_COUNT32, 0, true, 55300},
                    {RK_OBJ_COUNT32, 1, true, 7731},     {RK_OBJ_COUNT32, 2, true, 11},
                    {RK_OBJ_COUNT32, 3, true, 321},      {RK_OBJ_COUNT32, 4, true, 3000000000.0},
                    {RK_OBJ_LAYOUT, 0, true, 0x1E00}};
    nodes_metric_t mw[16];
    n = nodes_metrics("bad", w, 15, mw, 16);
    const char *want_w[] = {"bad_bme690.temperature_c", "bad_bme690.humidity_pct", "bad_bme690.pressure_hpa",
                            "bad_bme690.iaq_accuracy",  "bad.reset_reason",        "bad_bme690.iaq",
                            "bad_bme690.static_iaq",    "bad_bme690.co2eq_ppm",    "bad_bme690.gas_ohm",
                            "bad.uptime_s",             "bad.display_full",        "bad.display_partial",
                            "bad.nvm_writes"};
    CHECK(n == 13, "status + wear count %d", n);
    for (int i = 0; i < 13 && i < n; i++) {
        CHECK(strcmp(mw[i].key, want_w[i]) == 0, "status + wear %d: %s", i, mw[i].key);
    }
    CHECK(n == 13 && mw[4].state && mw[4].value == 2.0f && mw[9].state && mw[9].value == 7731.0f &&
              mw[12].state && mw[12].value == 3000000000.0f,
          "status + wear values");
    // node status and wear without BSEC: the first count8 and count32 are theirs
    rk_obj_t w2[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 47},
                     {RK_OBJ_COUNT8, 0, true, 0},         {RK_OBJ_COUNT32, 0, true, 60},
                     {RK_OBJ_COUNT32, 1, true, 1},        {RK_OBJ_COUNT32, 2, true, 2},
                     {RK_OBJ_COUNT32, 3, true, 3},        {RK_OBJ_LAYOUT, 0, true, 0x1801}};
    n = nodes_metrics("k", w2, 8, mw, 16);
    CHECK(n == 7 && strcmp(mw[2].key, "k.reset_reason") == 0 && strcmp(mw[3].key, "k.uptime_s") == 0 &&
              strcmp(mw[5].key, "k.display_partial") == 0,
          "status + wear without bsec: %d", n);
    // bit 12 without its 3 count32: refused
    rk_obj_t w3[] = {{RK_OBJ_TEMPERATURE, 0, true, 22.0}, {RK_OBJ_HUMIDITY, 0, true, 47},
                     {RK_OBJ_COUNT32, 0, true, 1},        {RK_OBJ_LAYOUT, 0, true, 0x1001}};
    CHECK(nodes_metrics("k", w3, 4, mw, 16) == -1, "wear with one count32");
    // older metrics: not a state
    n = nodes_metrics("bad", g, 6, m, 16);
    CHECK(n == 5 && !m[0].state, "battery is not a state");
    // buffer too small
    CHECK(nodes_metrics("x", a, 11, m, 3) == -1, "max");
    (void)k;

    // names: letters, digits, '_' and '-', 1 to 15 characters, no '.'
    CHECK(nodes_name_ok("bad") && nodes_name_ok("balkon_2") && nodes_name_ok("Kueche-1"), "good names");
    CHECK(!nodes_name_ok("") && !nodes_name_ok("a.b") && !nodes_name_ok("a b") &&
              !nodes_name_ok("0123456789abcdef"), "bad names");

    // address text <-> bytes (most significant byte first, as printed)
    uint8_t ad[6];
    CHECK(nodes_addr_parse("C4:3F:1A:00:02:FE", ad) && ad[0] == 0xC4 && ad[5] == 0xFE, "addr parse");
    CHECK(!nodes_addr_parse("C4:3F:1A:00:02", ad) && !nodes_addr_parse("C4:3F:1A:00:02:FG", ad), "bad addr");
    nodes_addr_format(ad, k, sizeof(k));
    CHECK(strcmp(k, "C4:3F:1A:00:02:FE") == 0, "%s", k);

    // key text
    uint8_t key[16];
    CHECK(nodes_key_parse("231d39c1d7cc1ab1aee224cd096db932", key) && key[0] == 0x23 && key[15] == 0x32, "key");
    CHECK(!nodes_key_parse("231d39c1d7cc1ab1aee224cd096db93", key) && !nodes_key_parse("x31d39c1d7cc1ab1aee224cd096db932", key), "bad key");

    // packets lost between two accepted counters
    CHECK(nodes_missed(false, 0, 5) == 0, "first packet");
    CHECK(nodes_missed(true, 5, 6) == 0, "next");
    CHECK(nodes_missed(true, 5, 9) == 3, "3 lost");
    CHECK(nodes_missed(true, 5, 2000) == 0, "node restart: counter +1000 jump is not a loss");

    // silence level: 10 min warning, 30 min alarm (Thomas, 2026-11-30)
    const int64_t M = 60LL * 1000000;
    CHECK(nodes_silence(9 * M) == NODES_OK, "9 min");
    CHECK(nodes_silence(10 * M) == NODES_WARN, "10 min");
    CHECK(nodes_silence(29 * M) == NODES_WARN, "29 min");
    CHECK(nodes_silence(30 * M) == NODES_ALARM, "30 min");

    // bit 15 of the layout: the node wants a time reply; it is not a sensor
    rk_obj_t wt[] = {{RK_OBJ_TEMPERATURE, 0, true, 21.0}, {RK_OBJ_HUMIDITY, 0, true, 40},
                     {RK_OBJ_LAYOUT, 0, true, RK_LAYOUT_SHT4X | RK_LAYOUT_WANT_TIME}};
    CHECK(nodes_wants_time(wt, 3), "wants time");
    CHECK(nodes_metrics("bad", wt, 3, m, 8) == 2, "flag is not a position");
    wt[2].value = RK_LAYOUT_SHT4X;
    CHECK(!nodes_wants_time(wt, 3), "no flag");
    CHECK(!nodes_wants_time(wt, 2), "no layout object");

    // time reply data (protocol/README.md "Time reply") from the TZ rule of the hub
    rk_time_t tt;
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    nodes_time_info(1764950400, &tt);   // 2025-12-05 16:00 UTC, winter
    CHECK(tt.utc == 1764950400 && tt.off_min == 60 && tt.next_utc == 1774746000 && tt.next_off_min == 120,
          "winter: off %d next %u after %d", tt.off_min, tt.next_utc, tt.next_off_min);
    nodes_time_info(1780000000, &tt);   // 2026-05-28, summer
    CHECK(tt.off_min == 120 && tt.next_utc == 1792890000 && tt.next_off_min == 60, "summer: off %d next %u after %d",
          tt.off_min, tt.next_utc, tt.next_off_min);
    nodes_time_info(1774745999, &tt);   // one second before the change
    CHECK(tt.off_min == 60 && tt.next_utc == 1774746000, "just before: next %u", tt.next_utc);
    setenv("TZ", "UTC0", 1);
    tzset();
    nodes_time_info(1764950400, &tt);
    CHECK(tt.off_min == 0 && tt.next_utc == RK_TIME_NONE, "UTC: off %d next %u", tt.off_min, tt.next_utc);

    // removed sensor: the key goes after NODES_DROP_AFTER packets without it
    nodes_keys_t ks = {0};
    char drop[NODES_KEYS_MAX][48];
    nodes_metric_t p1[] = {{"bad_bme280.temperature_c", 21, false}, {"bad_bme280.humidity_pct", 40, false}, {"bad.battery_pct", 60, false}};
    nodes_metric_t p2[] = {{"bad_bme680.temperature_c", 21, false}, {"bad_bme680.humidity_pct", 40, false}, {"bad.battery_pct", 60, false}};
    CHECK(nodes_keys_update(&ks, p1, 3, drop, NODES_KEYS_MAX) == 0 && ks.n == 3, "first packet: n %d", ks.n);
    for (int i = 1; i < NODES_DROP_AFTER; i++) {
        CHECK(nodes_keys_update(&ks, p2, 3, drop, NODES_KEYS_MAX) == 0, "packet %d without bme280", i);
    }
    int nd = nodes_keys_update(&ks, p2, 3, drop, NODES_KEYS_MAX);
    CHECK(nd == 2 && !strcmp(drop[0], "bad_bme280.temperature_c") && !strcmp(drop[1], "bad_bme280.humidity_pct"),
          "drop after %d: %d", NODES_DROP_AFTER, nd);
    CHECK(ks.n == 3, "list: bme680 x 2 + battery, n %d", ks.n);
    CHECK(nodes_keys_update(&ks, p2, 3, drop, NODES_KEYS_MAX) == 0, "no second drop");
    // a key that comes back before NODES_DROP_AFTER starts again at 0
    nodes_metric_t p3[] = {{"bad.battery_pct", 60, false}};
    for (int i = 0; i < NODES_DROP_AFTER - 1; i++) {
        nodes_keys_update(&ks, p3, 1, drop, NODES_KEYS_MAX);
    }
    nodes_keys_update(&ks, p2, 3, drop, NODES_KEYS_MAX);
    for (int i = 0; i < NODES_DROP_AFTER - 1; i++) {
        CHECK(nodes_keys_update(&ks, p3, 1, drop, NODES_KEYS_MAX) == 0, "back: count again, %d", i);
    }
    CHECK(nodes_keys_update(&ks, p3, 1, drop, NODES_KEYS_MAX) == 2, "back: drop after 5 again");
    // drop list too small: the rest stays for the next packet
    nodes_keys_t k2 = {0};
    nodes_keys_update(&k2, p2, 3, drop, NODES_KEYS_MAX);
    for (int i = 0; i < NODES_DROP_AFTER - 1; i++) {
        nodes_keys_update(&k2, p3, 1, drop, NODES_KEYS_MAX);
    }
    CHECK(nodes_keys_update(&k2, p3, 1, drop, 1) == 1 && k2.n == 2, "max_drop 1: n %d", k2.n);
    CHECK(nodes_keys_update(&k2, p3, 1, drop, 1) == 1 && k2.n == 1, "rest next packet: n %d", k2.n);
    // full list: a new key is not kept
    nodes_keys_t k3 = {0};
    nodes_metric_t many[NODES_KEYS_MAX + 1];
    for (int i = 0; i <= NODES_KEYS_MAX; i++) {
        snprintf(many[i].key, sizeof(many[i].key), "x.k%d", i);
    }
    nodes_keys_update(&k3, many, NODES_KEYS_MAX + 1, drop, NODES_KEYS_MAX);
    CHECK(k3.n == NODES_KEYS_MAX, "full: n %d", k3.n);

    printf("%s (%d failures)\n", fails ? "FAILED" : "all tests passed", fails);
    return fails ? 1 : 0;
}
