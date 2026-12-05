#!/bin/bash
# Flash through the SAMD11 CMSIS-DAP of the XIAO with pyOCD (Seeed uses pyOCD 0.45.1 too).
# Homebrew OpenOCD 0.12.0 has no nRF54L target.
# More than one XIAO on USB: give the probe ID (pyocd list), for example: flash.sh 4AF6B066
set -e
NODE="$(cd "$(dirname "$0")/.." && pwd)"
. "$NODE/tools/env.sh"
U=()
if [ -n "$1" ]; then
    U=(-u "$1")
fi
pyocd flash -t nrf54l "${U[@]}" "$NODE/build/node/zephyr/zephyr.hex"   # one image, no MCUboot: no merged.hex
pyocd reset -t nrf54l "${U[@]}"
