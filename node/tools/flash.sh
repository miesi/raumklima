#!/bin/bash
# Flash through the SAMD11 CMSIS-DAP of the XIAO with pyOCD (Seeed uses pyOCD 0.45.1 too).
# Homebrew OpenOCD 0.12.0 has no nRF54L target.
set -e
NODE="$(cd "$(dirname "$0")/.." && pwd)"
. "$NODE/tools/env.sh"
pyocd flash -t nrf54l "$NODE/build/node/zephyr/zephyr.hex"   # one image, no MCUboot: no merged.hex
pyocd reset -t nrf54l
