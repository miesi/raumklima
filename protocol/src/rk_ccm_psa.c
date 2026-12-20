// AES-128-CCM with a 4 byte MIC through the PSA Crypto API (mbedTLS 4 in ESP-IDF 6, the PSA
// implementation of nRF Connect SDK). The caller must call psa_crypto_init() once before.
#include <string.h>

#include "psa/crypto.h"
#include "rk_bthome.h"

#define ALG PSA_ALG_AEAD_WITH_SHORTENED_TAG(PSA_ALG_CCM, RK_MIC_LEN)
// all object bytes of one packet (2026-12-20: 64 was less than RK_OBJ_BYTES_MAX, packets with
// node status and wear (69 bytes) could not be encrypted)
#define MAX_DATA RK_OBJ_BYTES_MAX

int rk_ccm_psa(int encrypt, const uint8_t key[RK_KEY_LEN], const uint8_t nonce[RK_NONCE_LEN], const uint8_t *in,
               size_t len, uint8_t *out, uint8_t mic[RK_MIC_LEN])
{
    if (len > MAX_DATA) {
        return -1;
    }
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&a, 128);
    psa_set_key_usage_flags(&a, encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&a, ALG);
    psa_key_id_t id;
    if (psa_import_key(&a, key, RK_KEY_LEN, &id) != PSA_SUCCESS) {
        return -1;
    }
    uint8_t buf[MAX_DATA + RK_MIC_LEN];
    size_t ol = 0;
    psa_status_t st;
    if (encrypt) {
        st = psa_aead_encrypt(id, ALG, nonce, RK_NONCE_LEN, NULL, 0, in, len, buf, sizeof(buf), &ol);
        if (st == PSA_SUCCESS && ol == len + RK_MIC_LEN) {
            memcpy(out, buf, len);
            memcpy(mic, buf + len, RK_MIC_LEN);
        }
    } else {
        // Own output buffer: with a wrong MIC, mbedTLS clears the whole output buffer that it
        // gets (2026-12-04: MAX_DATA bytes into the 16 byte buffer of the caller - the stack of
        // the hub console task was overwritten). out gets only len bytes.
        uint8_t plain[MAX_DATA];
        memcpy(buf, in, len);   // PSA wants the ciphertext and the tag in one buffer
        memcpy(buf + len, mic, RK_MIC_LEN);
        st = psa_aead_decrypt(id, ALG, nonce, RK_NONCE_LEN, NULL, 0, buf, len + RK_MIC_LEN, plain, sizeof(plain), &ol);
        if (st == PSA_SUCCESS && ol == len) {
            memcpy(out, plain, len);
        }
    }
    psa_destroy_key(id);
    return (st == PSA_SUCCESS && ol == (encrypt ? len + RK_MIC_LEN : len)) ? 0 : -1;
}
