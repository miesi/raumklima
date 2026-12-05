// Plain C parts of the node receiver (no ESP-IDF), with a host test in ../test.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rk_bthome.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NODES_NAME_LEN 16          // with the terminating 0
#define NODES_WARN_US (10LL * 60 * 1000000)    // no packet: warning (Thomas, 2026-11-30)
#define NODES_ALARM_US (30LL * 60 * 1000000)   // no packet: alarm
#define NODES_GAP_RESTART 100      // a larger counter step is a node restart, not a loss

typedef enum { NODES_OK, NODES_WARN, NODES_ALARM } nodes_level_t;

typedef struct {
    char key[48];
    float value;
} nodes_metric_t;

// Metrics of one packet (protocol/README.md, "Objects" and "On the hub"): the layout object
// tells the sensor of each position. Only valid values give a metric. Returns the number of
// metrics, or -1 if the objects do not agree with the layout (or max is too small).
// Without a layout object: SHT4x, and the other temperatures are DS18B20 (first node firmware).
int nodes_metrics(const char *name, const rk_obj_t *o, int n, nodes_metric_t *out, int max);

bool nodes_name_ok(const char *name);
bool nodes_addr_parse(const char *s, uint8_t addr[6]);   // "C4:3F:1A:00:02:FE"
void nodes_addr_format(const uint8_t addr[6], char *buf, size_t len);
bool nodes_key_parse(const char *hex, uint8_t key[RK_KEY_LEN]);   // 32 hex characters

// Measurements lost between the last accepted counter and this one.
uint32_t nodes_missed(bool have_last, uint32_t last, uint32_t counter);

nodes_level_t nodes_silence(int64_t age_us);

// true if the layout object has RK_LAYOUT_WANT_TIME (protocol/README.md "Time reply")
bool nodes_wants_time(const rk_obj_t *o, int n);

// Time reply data (protocol/README.md "Time reply") for UTC now, from the TZ rule of the C
// library (tzset()): offset now, the next change in 400 days (or RK_TIME_NONE) and the offset
// after it.
void nodes_time_info(int64_t now, rk_time_t *out);

#ifdef __cplusplus
}
#endif
