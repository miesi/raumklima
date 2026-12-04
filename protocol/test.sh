#!/bin/sh
# Host test of the shared protocol code (plain C11, OpenSSL 3 for AES-CCM on the host).
set -e
cd "$(dirname "$0")"
SSL="${OPENSSL_PREFIX:-$(brew --prefix openssl@3 2>/dev/null || echo /usr)}"
out="${TMPDIR:-/tmp}/rk_test_bthome"
cc -std=c11 -Wall -Wextra -Werror -O1 -Iinclude -I"$SSL/include" \
   src/rk_bthome.c src/rk_selftest.c test/test_bthome.c test/ccm_openssl.c -L"$SSL/lib" -lcrypto -lm -o "$out"
"$out"
