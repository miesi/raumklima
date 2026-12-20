// Radio protocol v0: BTHome v2 service data, encrypted (see ../README.md). Plain C11, no
// platform headers: the node (Zephyr), the hub (ESP-IDF) and the host test use this file.
// AES-CCM comes from the caller (rk_ccm_fn): PSA Crypto on the devices, OpenSSL in the test.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RK_BTHOME_UUID 0xFCD2
#define RK_BTHOME_DEVINFO_ENC 0x41   // encrypted, not trigger based, version 2
#define RK_KEY_LEN 16
#define RK_OBJ_BYTES_MAX 96   // object bytes of one packet: buffer size of node and hub
#define RK_NONCE_LEN 13
#define RK_MIC_LEN 4

// object IDs (bthome.io/format) that version 0 uses
#define RK_OBJ_BATTERY 0x01       // uint8, %
#define RK_OBJ_TEMPERATURE 0x02   // sint16, 0.01 degrees C
#define RK_OBJ_HUMIDITY 0x03      // uint16, 0.01 %
#define RK_OBJ_PRESSURE 0x04      // uint24, 0.01 hPa
#define RK_OBJ_ILLUMINANCE 0x05   // uint24, 0.01 lx
#define RK_OBJ_COUNT8 0x09        // uint8: BSEC IAQ accuracy, reset cause
#define RK_OBJ_VOLTAGE 0x0C       // uint16, 0.001 V
#define RK_OBJ_MOISTURE 0x14      // uint16, 0.01 %
#define RK_OBJ_COUNT16 0x3D       // uint16: BSEC IAQ, static IAQ, CO2 eq. ppm, bVOC eq. 0.01 ppm
#define RK_OBJ_COUNT32 0x3E       // uint32: gas resistance (ohm), uptime (s), wear counters
#define RK_OBJ_LAYOUT 0xF0        // uint16, our sensor bit mask (BTHome: device type id)

// time reply, hub to node (README "Time reply")
#define RK_OBJ_TIMESTAMP 0x50     // uint32, s UTC (BTHome)
#define RK_OBJ_TZ_NOW 0xF8        // sint16, min: local time - UTC (ours)
#define RK_OBJ_TZ_NEXT 0xF9       // uint32, s UTC of the next offset change (ours)
#define RK_OBJ_TZ_AFTER 0xFA      // sint16, min: offset after that change (ours)
#define RK_TIME_NONE 0xFFFFFFFFu  // RK_OBJ_TZ_NEXT: no change in the next 400 days

// layout bits (README.md, "Objects")
#define RK_LAYOUT_SHT4X 0x0001
#define RK_LAYOUT_BME280 0x0002
#define RK_LAYOUT_BME680 0x0004
#define RK_LAYOUT_OW_SHIFT 4      // bits 4-5: number of DS18B20
#define RK_LAYOUT_OW_MASK 0x0030
#define RK_LAYOUT_BATTERY 0x0040
#define RK_LAYOUT_CHIRP 0x0080
#define RK_LAYOUT_BH1750 0x0100
#define RK_LAYOUT_BSEC 0x0200     // BSEC values: of the BME690 if RK_LAYOUT_BME690, else of the BME680
#define RK_LAYOUT_BME690 0x0400
#define RK_LAYOUT_NODE_STATUS 0x0800   // count32 uptime s, count8 reset cause (README "Node status")
#define RK_LAYOUT_WEAR 0x1000          // 3 x count32: display full, display partial, NVM writes
#define RK_LAYOUT_WANT_TIME 0x8000   // flag: the node wants a time reply (version 1)

#define RK_E_SHORT -1    // data too short or object cut
#define RK_E_FORMAT -2   // not encrypted BTHome v2, wrong UUID, unknown object, wrong order
#define RK_E_MIC -3      // AES-CCM check failed (other key, other address, changed data)
#define RK_E_SPACE -4    // output buffer too small
#define RK_E_STALE -5    // time reply for another counter (old or recorded)

// encrypt != 0: in = plaintext, writes out and mic. encrypt == 0: in = ciphertext, checks mic,
// writes out. Returns 0 if successful (decrypt: only if the MIC is correct). out has room for
// len bytes only: the function must not write more.
typedef int (*rk_ccm_fn)(int encrypt, const uint8_t key[RK_KEY_LEN], const uint8_t nonce[RK_NONCE_LEN],
                         const uint8_t *in, size_t len, uint8_t *out, uint8_t mic[RK_MIC_LEN]);

// addr: the BLE address in the order that people read it (most significant byte first).
// svc: the service data from the UUID on (D2 FC 41 ...). Returns its length, 0 on an error.
size_t rk_bthome_encrypt(const uint8_t key[RK_KEY_LEN], const uint8_t addr[6], uint32_t counter,
                         const uint8_t *objs, size_t n, uint8_t *svc, size_t svc_len, rk_ccm_fn ccm);

// *n: in = size of objs, out = number of object bytes. Returns 0 or RK_E_*.
int rk_bthome_decrypt(const uint8_t key[RK_KEY_LEN], const uint8_t addr[6], const uint8_t *svc, size_t len,
                      uint8_t *objs, size_t *n, uint32_t *counter, rk_ccm_fn ccm);

typedef struct {
    uint8_t id;      // RK_OBJ_*
    uint8_t index;   // 0 for the first object of this ID, 1 for the second ...
    bool valid;      // false: the node had no value (0x7FFF, battery 0xFF)
    double value;    // in the unit of the object (degrees C, %, V)
} rk_obj_t;

// Returns the number of objects (at most max), or RK_E_*. Object IDs must be in numerical
// order and known to version 0.
int rk_bthome_parse(const uint8_t *objs, size_t n, rk_obj_t *out, int max);

// Appends one object. valid == false writes the "no value" marker. Returns the bytes written,
// 0 if the buffer is too small, the object ID is unknown or the value is out of range.
size_t rk_bthome_put(uint8_t *buf, size_t len, uint8_t id, double value, bool valid);

// Reset cause of a node (README "Node status"): the codes of the count 0x09 of layout bit 11
enum {
    RK_RESET_POWER_ON = 0,   // power-on or brownout: no cause in the reset register
    RK_RESET_PIN = 1,
    RK_RESET_SOFTWARE = 2,
    RK_RESET_WATCHDOG = 3,
    RK_RESET_LOCKUP = 4,
    RK_RESET_DEBUG = 5,
    RK_RESET_WAKEUP = 6,   // wake-up from System OFF
    RK_RESET_OTHER = 7,
};

// Short text of a reset cause code; "unknown" for a code that is not in the list.
const char *rk_reset_cause_text(int code);

// Replay protection on the receiver: accepts a counter only if it is more than the last one
// that it accepted. The first counter after a start is accepted.
typedef struct {
    bool have;
    uint32_t last;
} rk_replay_t;
bool rk_replay_accept(rk_replay_t *r, uint32_t counter);

// Time reply (README "Time reply"). off_min: local time - UTC in minutes.
typedef struct {
    uint32_t utc;
    int16_t off_min;
    uint32_t next_utc;   // RK_TIME_NONE: no change
    int16_t next_off_min;
} rk_time_t;

// Hub: the service data of a reply to the node packet with node_counter. hub_addr: the address
// that the hub sends with, most significant byte first. Returns its length, 0 on an error.
size_t rk_time_reply_make(const uint8_t key[RK_KEY_LEN], const uint8_t hub_addr[6], uint32_t node_counter,
                          const rk_time_t *t, uint8_t *svc, size_t len, rk_ccm_fn ccm);

// Node: 0 if svc is a correct reply to the packet with counter expected; else RK_E_*.
int rk_time_reply_check(const uint8_t key[RK_KEY_LEN], const uint8_t hub_addr[6], const uint8_t *svc, size_t len,
                        uint32_t expected, rk_time_t *t, rk_ccm_fn ccm);

// The offset in minutes that applies at utc.
int rk_time_offset_at(const rk_time_t *t, uint32_t utc);

// Platform AES-CCM: rk_ccm_psa.c (devices; call psa_crypto_init() first).
int rk_ccm_psa(int encrypt, const uint8_t key[RK_KEY_LEN], const uint8_t nonce[RK_NONCE_LEN], const uint8_t *in,
               size_t len, uint8_t *out, uint8_t mic[RK_MIC_LEN]);

// Runs vector 1 of bthome.io/encryption through ccm: 0 = good, 1 encrypt, 2 decrypt, 3 MIC check.
int rk_selftest(rk_ccm_fn ccm);

#ifdef __cplusplus
}
#endif
