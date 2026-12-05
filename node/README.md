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
  1. reads the air sensors (SHT45 high repeatability; BME280 and BME680 forced, x1),
  2. starts a temperature conversion on all DS18B20 (10 bit, 187.5 ms), then reads each one,
  3. makes the objects in the order of `../protocol/README.md`,
  4. increases the counter, encrypts, and sends 3 extended advertising packets with 50 ms to
     150 ms between them.
- DS18B20: the node searches the bus only at start. It keeps at most 3 sensors in the order
  of their ROM ID. Their positions do not change while the node operates: a sensor that does
  not answer gives "no value". A new sensor needs a restart of the node.
- Air sensors: SHT4x, BME280 and BME680 in the devicetree. A sensor that is not ready at start
  is not in the layout object (`../protocol/README.md`).
- The counter and the key are in the Zephyr settings (flash). At start, the node adds 1000 to
  the saved counter. It saves the counter each 1000 measurements.
- A node without a key does not send.

## Hardware of node 2 (2026-12-05)

- Seeed XIAO nRF54L15 with a LiPo cell on the battery pads of the board.
- BME280 on D4/D5 as node 1 (2026-12-05: works without the breadboard; with it, the I2C bus
  did not answer).
- DS2482-100 with 2 x DS18B20 on the second I2C bus `i2c30`: D12 (SDA, P0.04) and D11 (SCL,
  P0.03), pads on the back. The Zephyr DS2484 driver operates it: it uses only commands that
  the DS2482-100 also has (VERIFIED: `zephyr/drivers/w1/w1_ds2484.c`; test 2026-12-05: 2
  DS18B20, 18.00 and 21.50 degrees C, on the hub as `bad_ow1`, `bad_ow2`).
- Both I2C buses have all sensors in the devicetree. The node uses the first ready sensor
  of each type and the first ready 1-Wire master. `rk status` shows the bus.
- Sharp Memory Display 1.3 inch, sold as "168 x 144" (Thomas, 2026-11-26). The panel is 144
  pixels wide and has 168 lines (VERIFIED 2026-12-05: with 168 wide, text was random dots;
  with 144 x 168 it is readable). Zephyr driver `sharp,ls0xx`,
  type LS013B7DH05 in its list, VERIFIED: `dts/bindings/display/sharp,ls0xx.yaml`):

| Display pin | XIAO | nRF54L15 | Function |
|---|---|---|---|
| SCLK | D8 | P2.01 | SPI clock, `spi00` of the board |
| MOSI (DI) | D10 | P2.02 | SPI data |
| CS | D3 | P1.07 | chip select, active high |
| EXTIN | D2 | P1.06 | VCOM toggle from the node (driver thread, 1 Hz) |
| EXTMD | 3V3 | - | VCOM through EXTIN |
| DISP | 3V3 | - | display always on |

VERIFIED: D-pin to port mapping in `boards/seeed/xiao_nrf54l15/seeed_xiao_connector.dtsi`,
`spi00` pins in `xiao_nrf54l15-pinctrl.dtsi` (NCS v3.4.3).

## One firmware for all nodes

- All nodes have the same firmware. The devicetree has all sensors, the display and the
  battery input. A sensor that does not answer at start is not used.
- The display cannot be detected (it has no read line). The setting `rk display on|off`
  (default off) enables it. With the display on, the node sets bit 15 of the layout ("wants
  time") and receives the time reply of the hub.
- The battery cannot be detected reliably: without a cell, the charger output on the battery
  pads also has a voltage (ASSUMPTION). The setting `rk battery on|off` (default off) enables
  the measurement. Thus a battery can also be soldered to node 1 later.

## Battery

- Measurement: the board has a divider 1:2 from the battery to AIN7 (P1.14), switched with
  P1.15 (`vbat-pwr` in the board devicetree). VERIFIED: Seeed schematic XIAO nRF54L15 V1.2
  ("Battery voltage = ADC sampling voltage * 2.0") and Seeed wiki (AIN7_VBAT, P1.14).
- The node switches the divider on only for the measurement (once each interval), because the
  divider takes current from the cell all the time.
- Percent from the voltage, LiPo table (ASSUMPTION: a typical curve at low load, not from the
  data of this cell): 4.20 V = 100 %, 3.85 V = 55 %, 3.73 V = 20 %, 3.61 V = 5 %, 3.27 V = 0 %,
  linear between the points of the table in `src/nodelogic.c`.
- Capacity: `rk capacity <mAh>` (saved, 50 to 20000; Thomas' cell: 3700 mAh printed on it).
  At this time only `rk status` uses it (remaining mAh = percent x capacity). The percent
  comes from the voltage only. A later use: battery life from the measured current.
- While USB charges the cell, the voltage is higher than at rest. Then the percent is too high
  (ASSUMPTION: the charge state is not available to the nRF54L15).
- Radio: battery (0x01, %) and voltage (0x0C) with layout bit 6 (`../protocol/README.md`).

## Display

- Drawing: own framebuffer `src/fb.c` (host test), written with `display_write()` of the
  ls0xx driver. Format: one line after the other, least significant bit = left pixel,
  1 = white. The Zephyr character framebuffer (CFB) gave only random dots (2026-12-05); its
  fonts (10x16, 15x24, 20x32) are used.
- Layout (144 x 168 pixels, portrait):
  - line 1: time HH:MM (large); on the right a battery symbol with 4 bars and the percent.
  - line 2: date DD.MM.YYYY.
  - then the values: one air sensor (SHT4x, else BME280, else BME680): temperature and
    humidity; pressure; the DS18B20, one in each line.
  - last line: status (no time, no hub, two hubs).
- Update: each minute, or each second with `rk seconds on` (for the measurement of the power
  consumption, `../docs/plan.md`).
- Time: only after a time reply of the hub (`../protocol/README.md`, "Time reply"). No reply
  for 3600 s: the notice "no hub". After 24 h without a reply, the node does not show the time
  (`../docs/plan.md`).
- Battery symbol: frame with a contact, 4 bars (one bar for each 25 %, rounded up). Battery
  off: no symbol.

## Found on the hardware (2026-12-04)

- Zephyr `w1_reset_select()` sends SKIP ROM if the devicetree has fewer than 2 devices on the
  bus (VERIFIED: `zephyr/drivers/w1/w1_net.c`, `reset_select()`). The node finds the DS18B20
  at run time, thus all sensors answered at the same time: the same data from both, with a
  wrong CRC. `CONFIG_W1_NET_FORCE_MULTIDROP_ADDRESSING=y` corrects it.
- The 2 DS18B20 have ROM IDs that end in `19 01` and `20 01`. ASSUMPTION: not Maxim parts.
  They operate at 10 bit with a correct CRC.

- 2026-12-05: with a BME280 and a BME680 both at 0x76, the BME280 gave 71.9 degrees C, 17.6 % and
  1196 hPa. Alone at 0x76 the same BME280 gives 23.4 degrees C, 43.5 % and 1018.7 hPa (hub BME690:
  1019.0 hPa). ASSUMPTION: the two chips answered at the same time; the bus gives the AND of the
  two answers (0x60 AND 0x61 = 0x60 as chip ID, mixed calibration data). Two sensors of this
  type need different addresses.
- The Zephyr BME680 driver was "ready" at 0x76 with a BME280 there (its chip ID check runs in
  the power management start). Thus the node uses a sensor only if a first measurement at start
  is successful.
- 2026-12-05: the Pimoroni BME680 answers at 0x76 (chip ID 0x61, variant 0x00, VERIFIED). The
  devicetree has BME280 and BME680 at 0x76 and at 0x77. Each driver checks the chip ID; the
  node uses the first ready one of each type. Test: 23.82 / 24.28 degrees C, 46.5 %,
  1020.8 hPa, on the hub as `balkon_bme680.*`. ASSUMPTION: the gas heater (Zephyr: always on)
  makes the BME680 temperature increase.

- 2026-12-05, node 2: 1 MHz on `spi00` gave -EINVAL. `spi00` runs from 128 MHz with an even
  divisor of 4 to 126 (VERIFIED: nrfx `nrf54l15_application_peripherals.h`). Now 1.067 MHz.
- 2026-12-05, node 2: all I2C devices time out (`i2c scan` very slow, no device; SHT4x and
  DS2484 init -116). The BME280 is not found. Cause not known (wiring, pull-up resistors).
- 2026-12-05, node 2, display: first nothing (breadboard), then changing dots. Found with
  `rk lcdtest`: raw clear and stripes correct, stripes through the driver correct, CFB picture
  random dots. Causes: the CFB drawing and the width (144, not 168). Also set: CS setup and
  hold 6 us and 1.016 MHz (ASSUMPTION: needed; not tested one by one).
- 2026-12-05, node 2: battery 3704 mV to 3722 mV with USB connected (not measured with a
  meter). Time reply: received 57 ms to 196 ms after the first packet; time error +-0.5 s.

## Console (Zephyr shell)

| Command | Function |
|---|---|
| `rk status` | address, key set yes/no, counter, interval, sensors, last values |
| `rk key <32 hex characters>` | set the key (from `node add` on the hub) |
| `rk interval <s>` | set the measurement interval |
| `rk send` | measure and send now |
| `rk selftest` | AES-CCM against the BTHome example |
| `rk display on\|off` | display and time reply on or off (saved) |
| `rk battery on\|off` | battery measurement on or off (saved) |
| `rk seconds on\|off` | display each second or each minute (saved) |
| `rk capacity <mAh>` | capacity of the cell (saved) |
| `rk lcdtest white\|black\|stripes\|drv\|resume [rev] [cslow]` | display diagnosis: raw commands past the driver (`drv`: through the driver); stops the redraw until `resume` |
| `i2c scan i2c@c8000` | devices on the sensor bus (Zephyr I2C shell) |

## Test

- Host test of the shared code: `../protocol/test.sh`. Host test of the node logic (battery
  percent, display time): `tools/test_host.sh`.
- Device: `rk status` shows the values. The hub shows the node values with the correct
  counter. A packet with a changed byte is refused by the hub (MIC).
