#!/bin/bash
# Host tests for the parts of the hub firmware that are plain C (no ESP-IDF).
# Usage: hub/tools/test_host.sh
set -e
cd "$(dirname "$0")/.."
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
cc -std=c11 -Wall -Wextra -Werror -O1 -Icomponents/knx/include \
   components/knx/knx_proto.c components/knx/test/test_knx_proto.c -lm -o "$out/test_knx_proto"
"$out/test_knx_proto"
cc -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O1 -Icomponents/nodes/include -I../protocol/include \
   components/nodes/nodes_logic.c components/nodes/test/test_nodes_logic.c -o "$out/test_nodes_logic"
"$out/test_nodes_logic"
../protocol/test.sh
cc -std=c11 -Wall -Wextra -Werror -O1 -Icomponents/ui \
   components/ui/ui_table.c components/ui/test/test_ui_table.c -o "$out/test_ui_table"
"$out/test_ui_table"
# collectd protocol: libgcrypt (Homebrew) as crypto, as in collectd itself
cc -std=c11 -Wall -Wextra -Werror -O1 -Icomponents/carbon/include $(libgcrypt-config --cflags) \
   components/carbon/collectd_proto.c components/carbon/test/test_collectd_proto.c $(libgcrypt-config --libs) \
   -o "$out/test_collectd_proto"
"$out/test_collectd_proto"
