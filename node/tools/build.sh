#!/bin/bash
# Build the node firmware (sysbuild, as default in NCS). Output: node/build/node/zephyr/zephyr.hex
set -e
NODE="$(cd "$(dirname "$0")/.." && pwd)"
. "$NODE/tools/env.sh"
cd "$RK_NCS"
west build -b xiao_nrf54l15/nrf54l15/cpuapp -d "$NODE/build" "$NODE" "$@"
