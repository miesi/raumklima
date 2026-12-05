// Receiver for the sensor nodes: radio protocol v0 (../../../protocol/README.md).
// NimBLE extended scanning (passive), BTHome v2 encrypted service data, node registry in NVS.
// All hubs receive; values go to metrics (Carbon and KNX send them on the primary hub).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "nodes_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NODES_MAX 8   // Thomas: a maximum of 8 nodes
#define NODES_UNKNOWN_MAX 8

typedef struct {
    uint8_t addr[6];
    char name[NODES_NAME_LEN];
    // run time
    bool seen;
    int64_t last_us;          // esp_timer time of the last accepted measurement
    int8_t rssi;
    uint32_t counter;
    uint32_t rx;              // accepted measurements
    uint32_t repeats;         // repetitions of an accepted measurement (ignored)
    uint32_t missed;          // measurements lost (counter gaps)
    uint32_t mic_errors;      // packets that failed the AES-CCM check
    uint32_t old;             // packets with an old counter (replay or a node reset)
    nodes_level_t level;
} nodes_info_t;

typedef struct {
    uint8_t addr[6];
    int8_t rssi;
    int64_t last_us;
    uint32_t packets;
} nodes_unknown_t;

esp_err_t nodes_start(void);   // after netmgr_start(): NVS, NimBLE, scan, task

// key_out: the new random key (16 bytes) for the node console. Replaces a node with the same
// address or name.
esp_err_t nodes_add(const uint8_t addr[6], const char *name, uint8_t key_out[RK_KEY_LEN]);
esp_err_t nodes_set_key(const char *name, const uint8_t key[RK_KEY_LEN]);
esp_err_t nodes_del(const char *name);
int nodes_list(nodes_info_t *out, int max);
int nodes_unknown(nodes_unknown_t *out, int max);

typedef struct {
    bool scanning;
    uint32_t adv_seen;        // BTHome service data packets (all addresses)
    uint32_t queue_full;      // packets dropped because the task was busy
    int scan_rc;              // last ble_gap_ext_disc() result
    uint32_t replies;         // time replies sent (primary hub, protocol/README.md "Time reply")
    uint32_t reply_errors;
    int reply_rc;             // last error of a time reply
} nodes_status_t;
void nodes_get_status(nodes_status_t *out);

// Node warnings for the display ("balkon: no data 12 min"), "" if none. Separator "; ".
void nodes_warnings(char *buf, size_t len);

// Scan window in % of the 100 ms scan interval (10..100), RAM only. Default 100.
esp_err_t nodes_set_window(int pct);
int nodes_window(void);

#ifdef __cplusplus
}
#endif
