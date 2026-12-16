// Crypto of the collectd network protocol on the hub: PSA Crypto API (mbedTLS 4 in ESP-IDF 6).
// psa_crypto_init() is called by the nodes component at start (BTHome AES-CCM) and here again
// (it is safe to call more than once).
#include "collectd_psa.h"

#include <stdio.h>
#include <string.h>

#include "esp_random.h"
#include "psa/crypto.h"

static int sha1(const uint8_t *in, size_t n, uint8_t out[20])
{
    size_t ol = 0;
    return psa_hash_compute(PSA_ALG_SHA_1, in, n, out, 20, &ol) == PSA_SUCCESS && ol == 20 ? 0 : -1;
}

static int sha256(const uint8_t *in, size_t n, uint8_t out[32])
{
    size_t ol = 0;
    return psa_hash_compute(PSA_ALG_SHA_256, in, n, out, 32, &ol) == PSA_SUCCESS && ol == 32 ? 0 : -1;
}

static int hmac_sha256(const uint8_t *key, size_t kn, const uint8_t *in, size_t n, uint8_t out[32])
{
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, PSA_KEY_TYPE_HMAC);
    psa_set_key_bits(&a, PSA_BYTES_TO_BITS(kn));
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&a, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_key_id_t id;
    if (psa_import_key(&a, key, kn, &id) != PSA_SUCCESS) {
        return -1;
    }
    size_t ol = 0;
    psa_status_t st = psa_mac_compute(id, PSA_ALG_HMAC(PSA_ALG_SHA_256), in, n, out, 32, &ol);
    psa_destroy_key(id);
    return st == PSA_SUCCESS && ol == 32 ? 0 : -1;
}

// one AES-256 block (ECB, no padding): the OFB key stream of collectd_proto.c
static int aes256_block(const uint8_t key[32], const uint8_t in[16], uint8_t out[16])
{
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&a, 256);
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&a, PSA_ALG_ECB_NO_PADDING);
    psa_key_id_t id;
    if (psa_import_key(&a, key, 32, &id) != PSA_SUCCESS) {
        return -1;
    }
    uint8_t buf[16];
    size_t ol = 0;
    psa_status_t st = psa_cipher_encrypt(id, PSA_ALG_ECB_NO_PADDING, in, 16, buf, sizeof(buf), &ol);
    psa_destroy_key(id);
    if (st != PSA_SUCCESS || ol != 16) {
        return -1;
    }
    memcpy(out, buf, 16);
    return 0;
}

static int rnd(uint8_t *out, size_t n)
{
    esp_fill_random(out, n);   // RF on (Wi-Fi): true random numbers
    return 0;
}

const cd_crypto_t cd_crypto_psa = {sha1, sha256, hmac_sha256, aes256_block, rnd};

static int hexeq(const uint8_t *b, size_t n, const char *hex)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1 || v != b[i]) {
            return 0;
        }
    }
    return 1;
}

int cd_psa_selftest(void)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        return -1;
    }
    uint8_t o[32];
    // SHA-1("abc"), FIPS 180-2 appendix A
    if (sha1((const uint8_t *)"abc", 3, o) || !hexeq(o, 20, "a9993e364706816aba3e25717850c26c9cd0d89d")) {
        return -2;
    }
    // SHA-256("abc"), FIPS 180-2 appendix B
    if (sha256((const uint8_t *)"abc", 3, o) ||
        !hexeq(o, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")) {
        return -3;
    }
    // HMAC-SHA-256, RFC 4231 test case 2
    const char *d = "what do ya want for nothing?";
    if (hmac_sha256((const uint8_t *)"Jefe", 4, (const uint8_t *)d, strlen(d), o) ||
        !hexeq(o, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843")) {
        return -4;
    }
    // AES-256, FIPS-197 appendix C.3
    uint8_t key[32], pt[16];
    for (int i = 0; i < 32; i++) {
        key[i] = (uint8_t)i;
    }
    for (int i = 0; i < 16; i++) {
        pt[i] = (uint8_t)(i * 0x11);
    }
    if (aes256_block(key, pt, o) || !hexeq(o, 16, "8ea2b7ca516745bfeafc49904b496089")) {
        return -5;
    }
    return 0;
}
