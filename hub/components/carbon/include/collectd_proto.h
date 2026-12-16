// collectd network protocol (binary, UDP) with the security levels None, Sign and Encrypt.
// Spec: hub/docs/plan.md, "Metrics with the collectd network protocol" (from collectd 5.13.2
// src/network.c). Plain C: the crypto functions are arguments (host test: libgcrypt, device: PSA).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CD_PACKET_MAX 1452      // receive buffer of collectd (network_config_packet_size default)
#define CD_TYPE_HOST 0x0000
#define CD_TYPE_PLUGIN 0x0002
#define CD_TYPE_TYPE 0x0004
#define CD_TYPE_VALUES 0x0006
#define CD_TYPE_TIME_HR 0x0008
#define CD_TYPE_INTERVAL_HR 0x0009
#define CD_TYPE_SIGN_SHA256 0x0200
#define CD_TYPE_ENCR_AES256 0x0210
#define CD_DS_GAUGE 1

typedef enum { CD_SEC_NONE = 0, CD_SEC_SIGN, CD_SEC_ENCRYPT } cd_sec_t;

// each returns 0 on success
typedef struct {
    int (*sha1)(const uint8_t *in, size_t n, uint8_t out[20]);
    int (*sha256)(const uint8_t *in, size_t n, uint8_t out[32]);
    int (*hmac_sha256)(const uint8_t *key, size_t key_len, const uint8_t *in, size_t n, uint8_t out[32]);
    int (*aes256_block)(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]);   // one block, encrypt
    int (*random)(uint8_t *out, size_t n);
} cd_crypto_t;

// payload: the parts before the security wrapper
typedef struct {
    uint8_t *buf;
    size_t cap;    // the payload must fit into one packet with the wrapper (cd_payload_max)
    size_t len;
} cd_payload_t;

// bytes that the security wrapper adds (user name included)
size_t cd_overhead(cd_sec_t sec, const char *user);
// largest payload for one packet of CD_PACKET_MAX bytes
size_t cd_payload_max(cd_sec_t sec, const char *user);

// starts a payload with host, time and interval (seconds; sent as 2^-30 s units). -1: no room.
int cd_begin(cd_payload_t *p, uint8_t *buf, size_t cap, const char *host, uint64_t utc, uint32_t interval_s);
// one gauge: plugin and type parts, then the values part. -1: no room (nothing added).
int cd_add_gauge(cd_payload_t *p, const char *plugin, const char *type, double value);

// the datagram for the security level into out. Returns its length, 0 on error (no room,
// crypto error, user or password missing for Sign/Encrypt).
size_t cd_seal(const cd_payload_t *p, cd_sec_t sec, const char *user, const char *password, const cd_crypto_t *c,
               uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
