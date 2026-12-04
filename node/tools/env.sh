# Source this file: the NCS v3.4.3 environment from ../../nordic (nordic/setup.sh).
N="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)/nordic"
export ZEPHYR_BASE="$N/ncs-v3.4.3/zephyr"
export ZEPHYR_TOOLCHAIN_VARIANT=zephyr
export ZEPHYR_SDK_INSTALL_DIR="$N/zephyr-sdk-1.0.1"
export PATH="$N/venv/bin:$PATH"
export RK_NCS="$N/ncs-v3.4.3"
