// Vector 1 (bthome.io/encryption) through the AES-CCM of the platform: the device test of
// rk_ccm_psa.c. The host test does the same with OpenSSL.
#include <string.h>

#include "rk_bthome.h"

int rk_selftest(rk_ccm_fn ccm)
{
    static const uint8_t key[16] = {0x23, 0x1d, 0x39, 0xc1, 0xd7, 0xcc, 0x1a, 0xb1,
                                    0xae, 0xe2, 0x24, 0xcd, 0x09, 0x6d, 0xb9, 0x32};
    static const uint8_t addr[6] = {0x54, 0x48, 0xe6, 0x8f, 0x80, 0xa5};
    static const uint8_t objs[6] = {0x02, 0xca, 0x09, 0x03, 0xbf, 0x13};
    static const uint8_t want[17] = {0xd2, 0xfc, 0x41, 0xe4, 0x45, 0xf3, 0xc9, 0x96, 0x2b,
                                     0x33, 0x22, 0x11, 0x00, 0x6c, 0x7c, 0x45, 0x19};
    uint8_t svc[32], back[16];
    if (rk_bthome_encrypt(key, addr, 1122867, objs, sizeof(objs), svc, sizeof(svc), ccm) != sizeof(want) ||
        memcmp(svc, want, sizeof(want)) != 0) {
        return 1;   // encryption differs from the vector
    }
    size_t n = sizeof(back);
    uint32_t ctr;
    if (rk_bthome_decrypt(key, addr, want, sizeof(want), back, &n, &ctr, ccm) != 0 || n != sizeof(objs) ||
        memcmp(back, objs, n) != 0 || ctr != 1122867) {
        return 2;   // decryption of the vector failed
    }
    svc[5] ^= 1;
    n = sizeof(back);
    if (rk_bthome_decrypt(key, addr, svc, sizeof(want), back, &n, &ctr, ccm) != RK_E_MIC) {
        return 3;   // a changed byte was not found
    }
    // the largest packet (RK_OBJ_BYTES_MAX object bytes) there and back (2026-12-20: the PSA
    // wrapper refused more than 64 bytes); static: small stack of the hub console task
    static uint8_t big[RK_OBJ_BYTES_MAX], bsvc[RK_OBJ_BYTES_MAX + 16], bback[RK_OBJ_BYTES_MAX];
    for (size_t i = 0; i < sizeof(big); i++) {
        big[i] = (uint8_t)i;
    }
    size_t bl = rk_bthome_encrypt(key, addr, 7, big, sizeof(big), bsvc, sizeof(bsvc), ccm);
    n = sizeof(bback);
    if (bl == 0 || rk_bthome_decrypt(key, addr, bsvc, bl, bback, &n, &ctr, ccm) != 0 || n != sizeof(big) ||
        memcmp(bback, big, n) != 0) {
        return 4;   // the largest packet fails
    }
    return 0;
}
