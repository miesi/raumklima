// collectd network protocol, see collectd_proto.h and hub/docs/plan.md.
#include "collectd_proto.h"

#include <string.h>

static void put16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)v;
}

static void put64(uint8_t *b, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        b[i] = (uint8_t)(v >> (56 - 8 * i));
    }
}

static int part_string(cd_payload_t *p, uint16_t type, const char *s)
{
    size_t n = strlen(s) + 1;   // with the NUL
    if (p->len + 4 + n > p->cap || 4 + n > 0xFFFF) {
        return -1;
    }
    put16(p->buf + p->len, type);
    put16(p->buf + p->len + 2, (uint16_t)(4 + n));
    memcpy(p->buf + p->len + 4, s, n);
    p->len += 4 + n;
    return 0;
}

static int part_number(cd_payload_t *p, uint16_t type, uint64_t v)
{
    if (p->len + 12 > p->cap) {
        return -1;
    }
    put16(p->buf + p->len, type);
    put16(p->buf + p->len + 2, 12);
    put64(p->buf + p->len + 4, v);
    p->len += 12;
    return 0;
}

size_t cd_overhead(cd_sec_t sec, const char *user)
{
    size_t u = user ? strlen(user) : 0;
    return sec == CD_SEC_SIGN ? 36 + u : sec == CD_SEC_ENCRYPT ? 42 + u : 0;
}

size_t cd_payload_max(cd_sec_t sec, const char *user)
{
    size_t o = cd_overhead(sec, user);
    return o < CD_PACKET_MAX ? CD_PACKET_MAX - o : 0;
}

int cd_begin(cd_payload_t *p, uint8_t *buf, size_t cap, const char *host, uint64_t utc, uint32_t interval_s)
{
    p->buf = buf;
    p->cap = cap;
    p->len = 0;
    if (part_string(p, CD_TYPE_HOST, host) || part_number(p, CD_TYPE_TIME_HR, utc << 30) ||
        part_number(p, CD_TYPE_INTERVAL_HR, (uint64_t)interval_s << 30)) {
        p->len = 0;
        return -1;
    }
    return 0;
}

int cd_add_gauge(cd_payload_t *p, const char *plugin, const char *type, double value)
{
    size_t start = p->len;
    if (part_string(p, CD_TYPE_PLUGIN, plugin) || part_string(p, CD_TYPE_TYPE, type) || p->len + 15 > p->cap) {
        p->len = start;
        return -1;
    }
    uint8_t *b = p->buf + p->len;
    put16(b, CD_TYPE_VALUES);
    put16(b + 2, 15);
    put16(b + 4, 1);
    b[6] = CD_DS_GAUGE;
    // gauge: IEEE double, little endian (collectd htond() on a little-endian machine)
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    for (int i = 0; i < 8; i++) {
        b[7 + i] = (uint8_t)(bits >> (8 * i));
    }
    p->len += 15;
    return 0;
}

static size_t seal_sign(const cd_payload_t *p, const char *user, const char *pw, const cd_crypto_t *c, uint8_t *out,
                        size_t cap)
{
    size_t u = strlen(user), n = 36 + u + p->len;
    if (n > cap) {
        return 0;
    }
    // HMAC-SHA-256 over user + payload: write them to their places first
    memcpy(out + 36, user, u);
    memcpy(out + 36 + u, p->buf, p->len);
    put16(out, CD_TYPE_SIGN_SHA256);
    put16(out + 2, (uint16_t)(36 + u));
    if (c->hmac_sha256((const uint8_t *)pw, strlen(pw), out + 36, u + p->len, out + 4)) {
        return 0;
    }
    return n;
}

static size_t seal_encrypt(const cd_payload_t *p, const char *user, const char *pw, const cd_crypto_t *c,
                           uint8_t *out, size_t cap)
{
    size_t u = strlen(user), n = 42 + u + p->len, head = 4 + 2 + u + 16;
    if (n > cap || n > 0xFFFF) {
        return 0;
    }
    put16(out, CD_TYPE_ENCR_AES256);
    put16(out + 2, (uint16_t)n);
    put16(out + 4, (uint16_t)u);
    memcpy(out + 6, user, u);
    uint8_t *iv = out + 6 + u;
    uint8_t key[32], ks[16];
    if (c->random(iv, 16) || c->sha256((const uint8_t *)pw, strlen(pw), key) ||
        c->sha1(p->buf, p->len, out + head)) {
        memset(key, 0, sizeof(key));
        return 0;
    }
    memcpy(out + head + 20, p->buf, p->len);
    // AES-256-OFB: key stream block i = AES(key, block i - 1), block 0 = AES(key, IV)
    memcpy(ks, iv, 16);
    for (size_t o = head; o < n; o += 16) {
        if (c->aes256_block(key, ks, ks)) {
            memset(key, 0, sizeof(key));
            return 0;
        }
        for (size_t i = 0; i < 16 && o + i < n; i++) {
            out[o + i] ^= ks[i];
        }
    }
    memset(key, 0, sizeof(key));
    memset(ks, 0, sizeof(ks));
    return n;
}

size_t cd_seal(const cd_payload_t *p, cd_sec_t sec, const char *user, const char *password, const cd_crypto_t *c,
               uint8_t *out, size_t cap)
{
    if (sec == CD_SEC_NONE) {
        if (p->len > cap) {
            return 0;
        }
        memcpy(out, p->buf, p->len);
        return p->len;
    }
    if (!user || !user[0] || !password || !password[0] || !c) {
        return 0;
    }
    return sec == CD_SEC_SIGN ? seal_sign(p, user, password, c, out, cap) : seal_encrypt(p, user, password, c, out, cap);
}
