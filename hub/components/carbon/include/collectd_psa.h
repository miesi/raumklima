// PSA crypto functions for collectd_proto.c on the hub.
#pragma once

#include "collectd_proto.h"

extern const cd_crypto_t cd_crypto_psa;

// SHA-1, SHA-256 (FIPS 180-2), HMAC-SHA-256 (RFC 4231 case 2), AES-256 (FIPS-197 C.3).
// 0 = ok, negative = the number of the failed test.
int cd_psa_selftest(void);
