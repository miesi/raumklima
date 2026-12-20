// Plain C parts of the node receiver (no ESP-IDF), with a host test in ../test.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rk_bthome.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RK_OBJS_MAX 32             // objects of one node packet
#define NODES_NAME_LEN 16          // with the terminating 0
#define NODES_WARN_US (10LL * 60 * 1000000)    // no packet: warning (Thomas, 2026-11-30)
#define NODES_ALARM_US (30LL * 60 * 1000000)   // no packet: alarm
#define NODES_GAP_RESTART 100      // a larger counter step is a node restart, not a loss

typedef enum { NODES_OK, NODES_WARN, NODES_ALARM } nodes_level_t;

typedef struct {
    char key[48];
    float value;
    bool state;   // last value only (metrics_publish_state), for example the BSEC IAQ accuracy
} nodes_metric_t;

// Metrics of one packet (protocol/README.md, "Objects" and "On the hub"): the layout object
// tells the sensor of each position. Only valid values give a metric. Returns the number of
// metrics, or -1 if the objects do not agree with the layout (or max is too small).
// Without a layout object: SHT4x, and the other temperatures are DS18B20 (first node firmware).
int nodes_metrics(const char *name, const rk_obj_t *o, int n, nodes_metric_t *out, int max);

// Keys of the metrics of one node (hub docs/plan.md, "Sensor removed from a node").
#define NODES_KEYS_MAX 32   // metrics of one node (BSEC, 2026-12-20: up to 27)
#define NODES_DROP_AFTER 5   // accepted packets in sequence without a key: the key is deleted

typedef struct {
    char key[48];
    uint8_t missing;   // accepted packets in sequence without this key
} nodes_key_t;

typedef struct {
    nodes_key_t k[NODES_KEYS_MAX];
    int n;
} nodes_keys_t;

// One accepted packet with the metrics m[0..nm). A new key goes into the list (a full list does
// not keep it: such a key is never deleted). A key of the list that is not in m counts one
// packet more. After NODES_DROP_AFTER packets it leaves the list and goes into drop. Returns the
// number of keys in drop (at most max_drop; the others stay in the list for the next packet).
int nodes_keys_update(nodes_keys_t *ks, const nodes_metric_t *m, int nm, char (*drop)[48], int max_drop);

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
