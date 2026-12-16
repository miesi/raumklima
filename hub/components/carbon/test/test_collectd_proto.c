// Host test of collectd_proto.c. Crypto from libgcrypt, the library of collectd: the encrypted
// packet is decrypted here with the AES-256-OFB of libgcrypt, not with the OFB code of the
// encoder. Run: tools/test_host.sh
#include <gcrypt.h>
#include <stdio.h>
#include <string.h>

#include "collectd_proto.h"

static int s_fail;
#define CHECK(c, ...)                                         \
    do {                                                      \
        if (!(c)) {                                           \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);       \
            printf(__VA_ARGS__);                              \
            printf("\n");                                     \
            s_fail++;                                         \
        }                                                     \
    } while (0)

static int g_sha1(const uint8_t *in, size_t n, uint8_t out[20])
{
    gcry_md_hash_buffer(GCRY_MD_SHA1, out, in, n);
    return 0;
}

static int g_sha256(const uint8_t *in, size_t n, uint8_t out[32])
{
    gcry_md_hash_buffer(GCRY_MD_SHA256, out, in, n);
    return 0;
}

static int g_hmac(const uint8_t *key, size_t kn, const uint8_t *in, size_t n, uint8_t out[32])
{
    gcry_md_hd_t h;
    if (gcry_md_open(&h, GCRY_MD_SHA256, GCRY_MD_FLAG_HMAC) || gcry_md_setkey(h, key, kn)) {
        return -1;
    }
    gcry_md_write(h, in, n);
    memcpy(out, gcry_md_read(h, GCRY_MD_SHA256), 32);
    gcry_md_close(h);
    return 0;
}

static int g_aes(const uint8_t key[32], const uint8_t in[16], uint8_t out[16])
{
    gcry_cipher_hd_t h;
    if (gcry_cipher_open(&h, GCRY_CIPHER_AES256, GCRY_CIPHER_MODE_ECB, 0) || gcry_cipher_setkey(h, key, 32)) {
        return -1;
    }
    int r = gcry_cipher_encrypt(h, out, 16, in, 16) ? -1 : 0;
    gcry_cipher_close(h);
    return r;
}

static int fixed_iv(uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)(0xA0 + i);
    }
    return 0;
}

static const cd_crypto_t k_crypto = {g_sha1, g_sha256, g_hmac, g_aes, fixed_iv};

static void hex(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02x", b[i]);
    }
}

int main(void)
{
    gcry_check_version(NULL);
    uint8_t pb[CD_PACKET_MAX], out[CD_PACKET_MAX + 64];
    cd_payload_t p;
    char h[4 * CD_PACKET_MAX];

    // payload: host "h", time 1 s (2^30), interval 60 s, one gauge plugin "p" type "t" 1.5
    CHECK(cd_begin(&p, pb, sizeof(pb), "h", 1, 60) == 0, "begin");
    CHECK(cd_add_gauge(&p, "p", "t", 1.5) == 0, "gauge");
    hex(p.buf, p.len, h);
    const char *want = "0000000668" "00"                       // host "h"
                       "0008000c0000000040000000"              // time: 1 x 2^30
                       "0009000c0000000f00000000"              // interval: 60 x 2^30
                       "0002000670" "00"                       // plugin "p"
                       "0004000674" "00"                       // type "t"
                       "0006000f" "0001" "01" "000000000000f83f";   // 1 gauge, 1.5 little endian
    CHECK(strcmp(h, want) == 0, "payload\n got  %s\n want %s", h, want);

    // None: the payload unchanged
    size_t n = cd_seal(&p, CD_SEC_NONE, NULL, NULL, &k_crypto, out, sizeof(out));
    CHECK(n == p.len && memcmp(out, p.buf, n) == 0, "none");

    // Sign: [0200][36 + user][HMAC-SHA-256(password, user + payload)][user][payload]
    n = cd_seal(&p, CD_SEC_SIGN, "hub", "secret", &k_crypto, out, sizeof(out));
    CHECK(n == 36 + 3 + p.len, "sign length %zu", n);
    CHECK(out[0] == 0x02 && out[1] == 0x00 && out[2] == 0 && out[3] == 39, "sign header");
    uint8_t mac[32], msg[3 + CD_PACKET_MAX];
    memcpy(msg, "hub", 3);
    memcpy(msg + 3, p.buf, p.len);
    g_hmac((const uint8_t *)"secret", 6, msg, 3 + p.len, mac);
    CHECK(memcmp(out + 4, mac, 32) == 0 && memcmp(out + 36, "hub", 3) == 0 && memcmp(out + 39, p.buf, p.len) == 0,
          "sign content");

    // Encrypt: [0210][42 + user + payload][user length][user][IV][AES-256-OFB(SHA-1(payload) + payload)]
    n = cd_seal(&p, CD_SEC_ENCRYPT, "hub", "secret", &k_crypto, out, sizeof(out));
    CHECK(n == 42 + 3 + p.len, "encrypt length %zu", n);
    CHECK(out[0] == 0x02 && out[1] == 0x10 && ((out[2] << 8) | out[3]) == (int)n && out[4] == 0 && out[5] == 3 &&
              memcmp(out + 6, "hub", 3) == 0,
          "encrypt header");
    uint8_t iv[16], key[32], plain[20 + CD_PACKET_MAX], sha[20];
    fixed_iv(iv, 16);
    CHECK(memcmp(out + 9, iv, 16) == 0, "iv");
    g_sha256((const uint8_t *)"secret", 6, key);
    gcry_cipher_hd_t ch;
    gcry_cipher_open(&ch, GCRY_CIPHER_AES256, GCRY_CIPHER_MODE_OFB, 0);
    gcry_cipher_setkey(ch, key, 32);
    gcry_cipher_setiv(ch, iv, 16);
    gcry_cipher_decrypt(ch, plain, n - 25, out + 25, n - 25);
    gcry_cipher_close(ch);
    g_sha1(p.buf, p.len, sha);
    CHECK(memcmp(plain, sha, 20) == 0 && memcmp(plain + 20, p.buf, p.len) == 0, "decrypted with libgcrypt OFB");

    // sizes: a full payload fits into one packet with the wrapper
    CHECK(cd_overhead(CD_SEC_NONE, NULL) == 0 && cd_overhead(CD_SEC_SIGN, "hub") == 39 &&
              cd_overhead(CD_SEC_ENCRYPT, "hub") == 45,
          "overhead");
    CHECK(cd_payload_max(CD_SEC_ENCRYPT, "hub") == CD_PACKET_MAX - 45, "payload max");
    cd_payload_t q;
    uint8_t qb[100];   // begin 33 bytes, one gauge 35 bytes: one fits, two do not
    CHECK(cd_begin(&q, qb, sizeof(qb), "host", 1, 60) == 0, "small begin");
    int added = 0;
    while (cd_add_gauge(&q, "plugin", "type", 1.0) == 0) {
        added++;
    }
    CHECK(added == 1 && q.len <= sizeof(qb), "no room: nothing added (%d, %zu)", added, q.len);
    CHECK(cd_seal(&p, CD_SEC_SIGN, "", "secret", &k_crypto, out, sizeof(out)) == 0, "sign without user");
    CHECK(cd_seal(&p, CD_SEC_ENCRYPT, "hub", "", &k_crypto, out, sizeof(out)) == 0, "encrypt without password");
    CHECK(cd_seal(&p, CD_SEC_ENCRYPT, "hub", "secret", &k_crypto, out, 20) == 0, "out too small");

    if (s_fail) {
        printf("test_collectd_proto: %d failure(s)\n", s_fail);
        return 1;
    }
    printf("test_collectd_proto: ok\n");
    return 0;
}
