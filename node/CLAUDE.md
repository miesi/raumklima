# CLAUDE.md - raumklima node

Guidance for Claude Code in `node/`. The rules for the whole repository are in
`../CLAUDE.md`. Spec of this firmware: `README.md`. Radio data: `../protocol/README.md`.

## Environment

- NCS v3.4.3, Zephyr SDK 1.0.1 (ARM toolchain), Python venv with west and pyOCD 0.45.1: all in
  `../../nordic`, made by `../../nordic/setup.sh`. `tools/env.sh` sets the variables.
- Build: `tools/build.sh`. Flash: `tools/flash.sh` (pyOCD through the SAMD11 CMSIS-DAP of the
  XIAO). Homebrew OpenOCD 0.12.0 has no nRF54L target; do not use `west flash`.
- Board: `xiao_nrf54l15/nrf54l15/cpuapp`. The console is `/dev/cu.usbmodem*` (115200). The
  SAMD11 sends console data only while DTR is set: `../tools/serial_run.py --dtr`.
- More than one XIAO on USB (2026-12-05): `pyocd list` shows the probe IDs, `tools/flash.sh
  <probe ID>` flashes one. The console port name has the same ID:
  `/dev/cu.usbmodem<ID>3`. Node 1 `balkon`: 1CD31F3E (defective since 2026-12-16, deleted on
  the hub). Node 2 `bad` (e-paper, Logger HAT, battery): 4AF6B066.
- Host test of the node logic: `tools/test_host.sh`.
- Say before you flash a node.

## Rules

- The radio format comes only from `../protocol` (shared with the hub). Change the spec and
  its host test (`../protocol/test.sh`) first.
- Log lines as on the hub: `LOG_x("event=<what> key=value ...")`.
- Never print or commit a node key.
