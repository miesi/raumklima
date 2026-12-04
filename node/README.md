# Node firmware

Status: spec for node 1, 2026-12-04. The radio data is in `../protocol/README.md`. The system
plan is in `../docs/plan.md`.

## Hardware of node 1

- Seeed XIAO nRF54L15 (Zephyr board `xiao_nrf54l15/nrf54l15/cpuapp`).
- I2C on D4 (SDA, P1.10) and D5 (SCL, P1.11), instance `i2c22`, 100 kHz (VERIFIED: Zephyr
  `boards/seeed/xiao_nrf54l15/xiao_nrf54l15-pinctrl.dtsi`, NCS v3.4.3). Supply 3V3.
- SHT45 at 0x44, DS2484 at 0x18 with 2 x DS18B20.
- No battery, no display. Power through USB.
- Console: `uart20` through the SAMD11 on the board (USB CDC ACM, 115200 baud). The SAMD11
  is also the CMSIS-DAP debugger (VERIFIED: Zephyr board doc).

## Tools

- NCS v3.4.3 and Zephyr SDK 1.0.1 in `../../nordic` (`../../nordic/setup.sh`). nrfutil
  sdk-manager installs only to `/opt/nordic/ncs` on macOS (VERIFIED: its error message),
  thus west and the Zephyr SDK directly.
- Build: `node/tools/build.sh` (output `build/node/zephyr/zephyr.hex`, one image without
  MCUboot). Flash: `node/tools/flash.sh` with pyOCD 0.45.1, target `nrf54l`, as Seeed does it
  (VERIFIED: Seeed `platform-seeedboards/scripts/factory_reset/requirements.txt`). Homebrew
  OpenOCD 0.12.0 has no nRF54L target (VERIFIED: its `scripts/target`).
- Console: the SAMD11 sends data only while DTR is set (found 2026-12-04).

## Operation

- Each measurement interval (default 60 s, range 30 s to 3600 s), the node:
  1. reads the SHT45 (high repeatability),
  2. starts a temperature conversion on all DS18B20 (10 bit, 187.5 ms), then reads each one,
  3. makes the objects in the order of `../protocol/README.md`,
  4. increases the counter, encrypts, and sends 3 extended advertising packets with 50 ms to
     150 ms between them.
- DS18B20: the node searches the bus at start and each 10 measurements. It keeps at most 3
  sensors in the order of their ROM ID. A sensor that does not answer gives "no value".
- The counter and the key are in the Zephyr settings (flash). At start, the node adds 1000 to
  the saved counter. It saves the counter each 1000 measurements.
- A node without a key does not send.

## Found on the hardware (2026-12-04)

- Zephyr `w1_reset_select()` sends SKIP ROM if the devicetree has fewer than 2 devices on the
  bus (VERIFIED: `zephyr/drivers/w1/w1_net.c`, `reset_select()`). The node finds the DS18B20
  at run time, thus all sensors answered at the same time: the same data from both, with a
  wrong CRC. `CONFIG_W1_NET_FORCE_MULTIDROP_ADDRESSING=y` corrects it.
- The 2 DS18B20 have ROM IDs that end in `19 01` and `20 01`. ASSUMPTION: not Maxim parts.
  They operate at 10 bit with a correct CRC.

## Console (Zephyr shell)

| Command | Function |
|---|---|
| `rk status` | address, key set yes/no, counter, interval, sensors, last values |
| `rk key <32 hex characters>` | set the key (from `node add` on the hub) |
| `rk interval <s>` | set the measurement interval |
| `rk send` | measure and send now |
| `rk selftest` | AES-CCM against the BTHome example |

## Test

- Host test of the shared code: `../protocol/test.sh`.
- Device: `rk status` shows the values. The hub shows the node values with the correct
  counter. A packet with a changed byte is refused by the hub (MIC).
