// Host test for nodes_logic.c. Run: tools/test_host.sh
#include <stdio.h>
#include <string.h>

#include "nodes_logic.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    char k[48];
    rk_obj_t o = {.id = RK_OBJ_TEMPERATURE, .index = 0, .valid = true, .value = 21.0};
    CHECK(nodes_metric_key("bad", &o, k, sizeof(k)) && strcmp(k, "bad.temperature_c") == 0, "%s", k);
    o.index = 2;
    CHECK(nodes_metric_key("bad", &o, k, sizeof(k)) && strcmp(k, "bad_ow2.temperature_c") == 0, "%s", k);
    o = (rk_obj_t){.id = RK_OBJ_HUMIDITY};
    CHECK(nodes_metric_key("bad", &o, k, sizeof(k)) && strcmp(k, "bad.humidity_pct") == 0, "%s", k);
    o = (rk_obj_t){.id = RK_OBJ_BATTERY};
    CHECK(nodes_metric_key("x", &o, k, sizeof(k)) && strcmp(k, "x.battery_pct") == 0, "%s", k);
    o = (rk_obj_t){.id = RK_OBJ_VOLTAGE};
    CHECK(nodes_metric_key("x", &o, k, sizeof(k)) && strcmp(k, "x.voltage_v") == 0, "%s", k);
    o = (rk_obj_t){.id = RK_OBJ_MOISTURE};
    CHECK(nodes_metric_key("x", &o, k, sizeof(k)) && strcmp(k, "x.moisture_pct") == 0, "%s", k);
    o.index = 1;   // a second moisture sensor is not in protocol v0
    CHECK(!nodes_metric_key("x", &o, k, sizeof(k)), "second moisture");
    o = (rk_obj_t){.id = RK_OBJ_TEMPERATURE};
    CHECK(!nodes_metric_key("x", &o, k, 10), "buffer too small");

    // names: letters, digits, '_' and '-', 1 to 15 characters, no '.'
    CHECK(nodes_name_ok("bad") && nodes_name_ok("balkon_2") && nodes_name_ok("Kueche-1"), "good names");
    CHECK(!nodes_name_ok("") && !nodes_name_ok("a.b") && !nodes_name_ok("a b") &&
              !nodes_name_ok("0123456789abcdef"), "bad names");

    // address text <-> bytes (most significant byte first, as printed)
    uint8_t a[6];
    CHECK(nodes_addr_parse("C4:3F:1A:00:02:FE", a) && a[0] == 0xC4 && a[5] == 0xFE, "addr parse");
    CHECK(!nodes_addr_parse("C4:3F:1A:00:02", a) && !nodes_addr_parse("C4:3F:1A:00:02:FG", a), "bad addr");
    nodes_addr_format(a, k, sizeof(k));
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
