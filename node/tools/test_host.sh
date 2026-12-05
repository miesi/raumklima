#!/bin/sh
# Host test of the node logic (plain C11, no Zephyr): battery percent, display time.
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/rk_test_node"
cc -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O1 -Isrc -I../protocol/include \
   src/nodelogic.c src/fb.c ../protocol/src/rk_bthome.c test/test_logic.c -lm -o "$out"
"$out"
