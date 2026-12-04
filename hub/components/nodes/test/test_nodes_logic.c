// Host test for nodes_logic.c. Run: tools/test_host.sh
#include <stdio.h>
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

    printf("%s (%d failures)\n", fails ? "FAILED" : "all tests passed", fails);
    return fails ? 1 : 0;
}
