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

// Metric key of an object (protocol/README.md, "On the hub"). False if the object has no key
// in version 0 or buf is too small.
bool nodes_metric_key(const char *name, const rk_obj_t *o, char *buf, size_t len);

bool nodes_name_ok(const char *name);
bool nodes_addr_parse(const char *s, uint8_t addr[6]);   // "C4:3F:1A:00:02:FE"
void nodes_addr_format(const uint8_t addr[6], char *buf, size_t len);
bool nodes_key_parse(const char *hex, uint8_t key[RK_KEY_LEN]);   // 32 hex characters

// Measurements lost between the last accepted counter and this one.
uint32_t nodes_missed(bool have_last, uint32_t last, uint32_t counter);

nodes_level_t nodes_silence(int64_t age_us);

#ifdef __cplusplus
}
#endif
