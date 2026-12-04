// AES-128-CCM with a 4 byte MIC for the host test (OpenSSL 3, EVP API).
#include <openssl/evp.h>
#include <stdint.h>

int rk_ccm_openssl(int encrypt, const uint8_t key[16], const uint8_t nonce[13], const uint8_t *in, size_t len,
                   uint8_t *out, uint8_t mic[4])
{
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int ok = c != NULL, outl = 0;
    ok = ok && EVP_CipherInit_ex(c, EVP_aes_128_ccm(), NULL, NULL, NULL, encrypt);
    ok = ok && EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_CCM_SET_IVLEN, 13, NULL);
    ok = ok && EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_CCM_SET_TAG, 4, encrypt ? NULL : mic);
    ok = ok && EVP_CipherInit_ex(c, NULL, NULL, key, nonce, encrypt);
    ok = ok && EVP_CipherUpdate(c, NULL, &outl, NULL, (int)len);   // total length first (CCM)
    ok = ok && EVP_CipherUpdate(c, out, &outl, in, (int)len);      // decrypt: fails on a bad MIC
    if (ok && encrypt) {
        ok = EVP_CipherFinal_ex(c, out + outl, &outl) && EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_CCM_GET_TAG, 4, mic);
    }
    EVP_CIPHER_CTX_free(c);
    return ok ? 0 : -1;
}
