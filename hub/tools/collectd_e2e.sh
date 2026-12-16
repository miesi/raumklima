#!/bin/bash
# End-to-end test of the collectd protocol encoder (components/carbon/collectd_proto.c) against
# collectd 5.13.2 and go-carbon on the Mac (tools/receivers/start.sh carbon collectd).
# Expected: e2e_none, e2e_sign, e2e_encrypt arrive in go-carbon; the three e2e_bad_* do not.
# Usage: hub/tools/collectd_e2e.sh
set -eu
cd "$(dirname "$0")/.."
REPO="$(cd .. && pwd)"
RUNDIR="${RECEIVERS_RUNDIR:-$REPO/.receivers}"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
cc -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O1 -Icomponents/carbon/include $(libgcrypt-config --cflags) \
   components/carbon/collectd_proto.c tools/collectd_e2e.c $(libgcrypt-config --libs) -o "$out/collectd_e2e"
host="e2e-$$"
"$out/collectd_e2e" "$RUNDIR/collectd/auth" "$host" "$(date +%s)"
# write_graphite flushes each 10 s (FlushInterval), then go-carbon writes its cache to disk
sleep 20
dir="$RUNDIR/carbon/whisper/raumklima/$host"
rc=0
for p in e2e_none e2e_sign e2e_encrypt; do
    if [ -f "$dir/$p/temperature_c.wsp" ]; then echo "ok        $p arrived"
    else echo "FAIL      $p did not arrive"; rc=1; fi
done
for p in e2e_bad_plain e2e_bad_pw e2e_bad_sign; do
    if [ -e "$dir/$p" ]; then echo "FAIL      $p arrived (must be refused)"; rc=1
    else echo "ok        $p refused"; fi
done
echo "collectd log:"
grep -E "network plugin" "$RUNDIR/collectd/collectd.log" | tail -5
# remove the test metrics again
rm -rf "$dir"
exit $rc
