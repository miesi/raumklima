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

## Hardware of node 2 "bad" (2026-12-16)

Changed on 2026-12-16 (Thomas): the Sharp memory display is removed. Node 2 now has a Waveshare
1.54 inch e-paper display. Node 1 "balkon" is defective and deleted on the hub.

Changed on 2026-12-22 (Thomas): the Seeed XIAO Logger HAT (SHT40, BH1750, PCF8563) is removed.
The hub gives the time some seconds after a start, thus the clock of the HAT is not necessary.

- Seeed XIAO nRF54L15 with a LiPo cell on the battery pads of the XIAO.
- BME690 (0x76) and DS2482-100 with 2 DS18B20 on `i2c30` (D12/D11, see below). VERIFIED:
  `rk status` 2026-12-22.
- Waveshare 1.54 inch e-paper V2 (rev 2.1), 200 x 200 pixels, 4-wire SPI. ASSUMPTION: the
  controller is the SSD1681 (Zephyr example `waveshare_epaper_gdeh0154a07`: SSD1681, 200 x 200).

| Display pin | XIAO | nRF54L15 | Function |
|---|---|---|---|
| DIN | D10 | P2.02 | MOSI of `spi00` |
| CLK | D8 | P2.01 | SCK of `spi00` |
| CS | D3 | P1.07 | chip select, active low |
| DC | D2 | P1.06 | data/command |
| RST | D6 | P2.08 | reset, active low |
| BUSY | D7 | P2.07 | busy, active high |

- The display has no data line to the node. `spi00` has no MISO: D9 (P2.04, MISO in the board
  file) is free.
- D6/D7: the board file has `uart21` on with TX = D6 and RX = D7 (VERIFIED:
  `xiao_nrf54l15_nrf54l15_cpuapp.dts`, `xiao_nrf54l15-pinctrl.dtsi`). The overlay switches it off.
  The console is `uart20` (SAMD11).
- Second I2C bus `i2c30`: D12 (SDA, P0.04) and D11 (SCL, P0.03), pads on the back of the
  XIAO. DS2482-100 with 2 DS18B20. The Zephyr DS2484 driver operates it: it uses only commands
  that the DS2482-100 also has (VERIFIED: `zephyr/drivers/w1/w1_ds2484.c`; test 2026-12-05).
- Both I2C buses have all sensors in the devicetree. The node uses the first ready sensor
  of each type and the first ready 1-Wire master. `rk status` shows the bus.

VERIFIED: D-pin to port mapping in `boards/seeed/xiao_nrf54l15/seeed_xiao_connector.dtsi`,
`spi00` pins in `xiao_nrf54l15-pinctrl.dtsi` (NCS v3.4.3).

## Light (BH1750)

Node 2 has no BH1750 since 2026-12-22.

- One measurement each interval, one-time mode, high resolution (Zephyr driver default).
- Radio: illuminance (0x05, 0.01 lx) with layout bit 8 (`../protocol/README.md`). Without a
  ready BH1750 at start: not in the layout.

## Real-time clock (PCF8563)

No node has a PCF8563 since 2026-12-22. The code stays: it operates if the devicetree has a
node with the label `pcf8563`.

- The PCF8563 keeps UTC. The node writes the time of the hub into it: at the first time reply
  after the start, then at most once per hour.
- The node saves the offsets of the last time reply (offset now, next change, offset after it)
  in the settings (`rk/tz`), only when they change.
- At start, and when the last time reply is older than 3600 s: the node reads the PCF8563. A
  valid time (no voltage-low flag; the driver gives -ENODATA) with the saved offsets gives the
  shown time. The status line shows "RTC". A time from the PCF8563 does not expire.
- A time reply of the hub always has priority over the PCF8563.
- Without a PCF8563: as before (README "Display": "no hub" after 3600 s, no time after 24 h).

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

- Drawing: own framebuffer `src/fb.c` (host test) and `display_write()`. The Zephyr character
  framebuffer (CFB) gave only random dots on the Sharp display (2026-12-05); its fonts (10x16,
  15x24, 20x32) are used. The time can be drawn with each pixel doubled (40x64).
- Framebuffer format from `display_get_capabilities()` at start (`fb.c` has both, host test):
  - Sharp ls0xx: one row after the other, least significant bit = left pixel, 1 = white
    (VERIFIED 2026-12-05 with `rk lcdtest drv`).
  - SSD16xx: `SCREEN_INFO_MONO_VTILED` (one byte = 8 pixels on top of each other, byte index =
    (y / 8) x width + x), `SCREEN_INFO_MONO_MSB_FIRST` (bit 7 = the top pixel), 1 = white. The
    driver gives `PIXEL_FORMAT_MONO10` (1 = black), but it sends the bytes without a change and
    the panel shows 1 as white. VERIFIED 2026-12-22 on the panel: before the change, the
    picture was white on black. Now it is black on white and the orientation is correct.
- Layout (200 x 200 pixels, e-paper):
  - time HH:MM, 40x64 pixels for each character (full width).
  - date DD.MM.YYYY on the left, battery symbol with 4 bars and the percent on the right.
  - one air sensor (SHT4x, else BME280, else BME680): temperature and humidity (15x24).
  - pressure and light (10x16).
  - IAQ and its accuracy, for example "IAQ 57 (1/3)" (10x16). Accuracy 0 (run-in): "--". Not
    shown with three DS18B20 (no space).
  - the DS18B20, two in each line (10x16).
  - last line: status (no time, no hub, RTC, two hubs).
- A display less than 200 pixels wide (Sharp, 144 x 168): time 20x32, other lines as before.
- Update of an e-paper display (`SCREEN_INFO_EPD`):
  - Only when the picture changes (compared with the last written picture).
  - Partial refresh (devicetree profile `partial`). Each 30th refresh and the first one is a
    full refresh (`display_blanking_on()`, write, `display_blanking_off()`), against ghost
    images. VERIFIED 2026-12-22: no ghost images and no pale text after 20 fast refreshes.
  - The profile `partial` has the waveform of Waveshare (`boards/LICENSE.waveshare`). With the
    waveform in the OTP of the panel, black became almost white after 20 refreshes (VERIFIED
    2026-12-22). A partial refresh takes 0.6 s (OTP: 0.27 s).
  - After a partial refresh, `display.c` writes the image into the RAM for the old image (0x26).
    The driver of NCS v3.4.3 does not do this. ASSUMPTION: necessary (GxEPD2 does it for this
    panel; not tested one by one).
  - `rk seconds on` has no effect: an e-paper display does not refresh each second.
- Update of the Sharp display: each minute, or each second with `rk seconds on`.
- Time: from the hub (`../protocol/README.md`, "Time reply") or from the PCF8563 (README
  "Real-time clock"). No reply for 3600 s and no PCF8563: the notice "no hub". After 24 h
  without a reply and without a PCF8563, the node does not show the time (`../docs/plan.md`).
- Battery symbol: frame with a contact, 4 bars (one bar for each 25 %, rounded up). Battery
  off: no symbol.

## BSEC (IAQ): BME680 or BME690 (2026-12-20)

Thomas, 2026-12-20: "der bme680 kann doch mehr (CO2 aequivalent und tvoc mindestens). bau das
ein." Then: BME690 on node 2, BSEC each 300 s on the node (hub: 3 s).

- Build: `CMakeLists.txt` uses Bosch BSEC3 if the unpacked download is in
  `node/third_party/bsec3/` or `../hub/third_party/bsec3/` (git-ignored, Bosch license, see
  `../hub/README.md`). Library `release_bin/IAQ/bin/gcc/Cortex_M33F` (hard float ABI:
  `bsec.conf` sets `CONFIG_FPU`, `CONFIG_FP_HARDABI`, `CONFIG_FPU_SHARING`), configs
  `bme680_iaq_33v_{300s,3s}_4d` and `bme690_iaq_33v_{300s,3s}_4d`. The Bosch BME68x and BME690
  SensorAPIs (BSD-3) are downloaded at build time (same commits and SHA256 as the hub).
  Without BSEC3, the build uses the Zephyr BME680 driver as before, without IAQ, and a BME690
  is not used (Zephyr has no driver for it).
- One sensor gets BSEC: a BME690 (chip ID 0x61, variant 2), else a BME680 (variant 0); bus
  `i2c22`, then `i2c30`; 0x76, then 0x77 (`iaq_find()`, reads only chip ID and variant).
  Then the Zephyr BME680 driver does not touch any chip with ID 0x61. Limit: one BME68x/690
  for each node in a BSEC build.
- Start order: `iaq_find()`, the other air sensors, then BSEC, then the chip init (soft
  reset). Reason: after the reset the Zephyr driver gave 100 % humidity (VERIFIED 2026-12-20,
  first attempt with a BSEC error).
- A BSEC thread measures at the times that BSEC gives (`bsec_sensor_control()`). The main loop
  sends the last result each interval. The position of the sensor has the heat compensated
  temperature and humidity and the pressure of BSEC.
- Radio: layout bit 9 (and bit 10 for the BME690) and the count objects of
  `../protocol/README.md` ("BSEC values"). "No value" if the last result is older than 2
  sample periods + 10 s.
- VOC (VERIFIED: Integration Guide AN011-3301-00, p. 9-10): BME680 = breath VOC equivalent
  (ppm). BME690 = TVOC equivalent (ppb), but only in LP mode. Node 2 has the BME690 in ULP:
  thus no VOC value ("no VOC (BME690 in ULP)" in `rk status`). The TVOC output with a BME680
  gave -35 (2026-12-20).
- Mode: `rk iaq ulp` (default, one measurement each 300 s) or `rk iaq lp` (each 3 s), saved,
  then a restart. Bosch: do not change the mode during the life of a sensor (VERIFIED:
  Integration Guide p. 10). Node 2: ULP (Thomas, 2026-12-20). ASSUMPTION: LP takes
  approximately 10 times the current of ULP (Bosch current values: not read).
- State: the BSEC state (calibration) goes into the settings each 4 h, when the IAQ accuracy
  goes up (Thomas, 2026-12-20; `nl_bsec_save_due()`), at `rk iaq save` and before
  `rk iaq ulp|lp`; one key for each chip type (`bsec/s680`, `bsec/s690`), because a
  state is not for the other chip. At start the node loads it. A restart without a save loses
  up to 4 h of learning.
- Accuracy 1 for a long time is normal: Bosch: "Low accuracy, to reach high accuracy (3),
  please expose sensor once to good air (e.g. outdoor air) and bad air (e.g. box with exhaled
  breath) for auto-trimming", "for approximately 30 minutes each" (VERIFIED: Integration
  Guide AN011-3301-00, section 5.3.2.1, p. 51). On 2026-12-20 node 2 had accuracy 1 after
  2 h 09 min (26 ULP results), IAQ 179, CO2 eq. 1062 ppm.
- Meaning of the values: IAQ 0 to 500, lower is better; it is relative to the history of the
  sensor (4 days). Accuracy 0 = run-in, 3 = calibrated. The CO2 equivalent is an estimate from
  the gas resistance, not a CO2 measurement (`../hub/CLAUDE.md`: never instead of the SCD41).
- Plausibility: each Zephyr air sensor value must be -40 to 85 degrees C, 0 to 100 % and 300 to
  1100 hPa (`nl_air_plausible()`, host test). Else "no value"; at start the sensor is not used.
  Reason: on 2026-12-20 the Zephyr BME680 driver read the BME690 at 0x76 and sent 19.54 degrees
  C, 58.22 % and 3554.54 hPa.
- Test 2026-12-20, node 2:
  - BME680, ULP: first result IAQ 50, accuracy 0, CO2 eq. 500 ppm, bVOC eq. 0.50 ppm, gas
    260.3 kOhm, run-in ongoing; layout 0x8345; on the hub as `bad_bme680.*`.
  - BME690, ULP: first result IAQ 50, accuracy 0, CO2 eq. 500 ppm, no VOC, gas 161.4 kOhm,
    22.95 degrees C, 48.25 %, 980.29 hPa; layout 0x8741; on the hub as `bad_bme690.iaq`,
    `.static_iaq`, `.co2eq_ppm`, `.gas_ohm`, `.iaq_accuracy`, `.temperature_c`, `.humidity_pct`,
    `.pressure_hpa`.
- Open: the values after the run-in (hours) and after the calibration (days).

## Node status and wear counters (2026-12-20)

Thomas, 2026-12-20: "die node muss ihre uptime uebermitteln und man muss das auf der detail
seite sehen". Radio format: `../protocol/README.md`, "Node status" (layout bit 11) and "Wear
counters" (layout bit 12). Each node sends both.

- Uptime: `k_uptime_get()` / 1000, in s.
- Reset cause: `hwinfo_get_reset_cause()` once at start, then `hwinfo_clear_reset_cause()`
  (the nRF reset register keeps old causes until it is cleared). `nl_reset_code()` makes the
  code of the protocol from the Zephyr `RESET_*` bits (host test). The nRF54L15 has no
  power-on bit: no bit = power-on or brownout (VERIFIED: NCS v3.4.3
  `zephyr/drivers/hwinfo/hwinfo_nrf.c` sets no `RESET_POR` and no `RESET_BROWNOUT` for it).
- Wear counters for the life of the node: display full refreshes, display partial refreshes
  (`display_stats()`), NVM writes. Each settings write of the firmware goes through
  `nvm_save()`, which counts it. The counters are in the settings key `rk/wear` (3 x
  uint32). The node saves them each hour (`nl_hour_due()`); this save is an NVM write too.
  After a reset, up to one hour of counts is lost. The count starts at 0 with this firmware.
- Limit of the RRAM: 10000 writes for each 128 bit word line (see the protocol README). ZMS
  writes in a ring over its sectors (ASSUMPTION: thus one word line gets a write only after
  the ring went round). Flashing a firmware writes the RRAM too; the firmware does not count
  it.
- `rk status` shows the uptime, the reset cause and the counters.
- Test 2026-12-20, node 2 (BME690, no display):
  - Layout 0x1f41 (bits 11 and 12 set, bit 15 not set: `rk display off`).
  - Reset cause after the first pyOCD flash: "reset pin" (1); after the second: "software"
    (2). On the hub: `bad.uptime_s`, `bad.reset_reason` 2, `bad.display_full` 0,
    `bad.display_partial` 0, `bad.nvm_writes` 1 (the counter save at start).
  - Two faults found by the test: `rk_ccm_psa()` refused more than 64 bytes of objects
    ("event=encrypt_failed", 69 bytes), and the SoftDevice Controller accepted at most 62
    bytes of advertising data ("adv or scan rsp data too large (82 > max 62)"). Fixed:
    `MAX_DATA = RK_OBJ_BYTES_MAX`, `rk_selftest()` sends the largest packet there and back,
    `CONFIG_BT_CTLR_ADV_DATA_LEN_MAX=109`.
  - Saves (VERIFIED 2026-12-20 with the Carbon values of the hub, `bad.nvm_writes`,
    `bad_bme690.iaq_accuracy`, `bad.uptime_s`): uptime 730 s: 1 write (counter at start);
    uptime 1817 s: accuracy 0 to 1 and 2 writes (BSEC state); uptime 3690 s: 3 writes
    (`rk/wear`, `rk status`: "saved 800 s"). The log lines `event=state_saved` and
    `event=wear_saved` are not on the console (INF lines are not shown there).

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

- 2026-12-16, node 2 with the Logger HAT and the e-paper display (VERIFIED, console and hub):
  - start: `bh1750=1 rtc=1`, layout `0x8165` (SHT4x, BME680, 2 DS18B20, battery, BH1750,
    wants time). Display: `epd=1 format=1` (SSD16xx format from the capabilities).
  - BH1750 28.3 lx; on the hub `bad.illuminance_lx` 28.33.
  - PCF8563 new: "Clock integrity failed" (-ENODATA) until the first time reply. Then
    `rtc_written`, offsets saved.
  - Restart: `event=rtc_time utc=1797455738 tz=saved` 0.6 s after the start (Mac clock
    1797455736 .. 1797455744), the time reply of the hub 133 ms after the first packet.
  - Not tested: the picture on the panel (orientation, bit order), the partial refresh against
    ghost images, D9 as the supply of the HAT (the sensors answered before D9 was set too).

- 2026-12-22, e-paper module of node 2 on an ESP32 (VERIFIED, `epd-test`, not in this
  repository): the module is good. BUSY is high for 0.33 ms after a reset, 1.8 ms after 0x12
  and 3.5 s for each full refresh. Thomas saw all four images.
- 2026-12-22, node 2 without the Logger HAT, breadboard and jumper cables (VERIFIED,
  `rk epdtest`): with CS = D2 and DC = D3, commands arrived but data bytes did not
  (`no_data`), and the panel showed random dots. With CS = D3 and DC = D2: `ok`. The two
  lines are the other way on the cable. The devicetree now agrees with the cable.
  - The time "full (last 21 ms)" in `rk status` is not a fault. `display_blanking_off()` of
    the SSD16xx driver starts the refresh and does not wait for BUSY (VERIFIED:
    `ssd16xx_blanking_off()`). The good display has the same 21 ms. Thus the 20 ms of
    2026-12-16 did not show a fault.
  - The cause of 2026-12-16 is not known. ASSUMPTION: the same two lines.
  - The display shows time, date, battery and sensor values, solid black on white (VERIFIED,
    Thomas).

## Display test (`rk epdtest`)

The test uses the lines of the display directly, not the display driver:

1. Stop the redraw. Wait for the end of a refresh (10 s maximum).
2. Read BUSY with the internal pull-up, then with the internal pull-down.
3. Send a pulse on RST. Measure how long BUSY is high.
4. Send 0x12 (software reset). Measure how long BUSY is high.
5. Send 0x22 with the data byte 0xc0 (supply on, no refresh), then 0x20. Measure BUSY. If the
   data byte does not arrive, the controller uses the reset value 0xff and does a full refresh
   (3.5 s). Thus a time of 1 s or more shows that the DC line is defective.
6. Show black, then white. Measure BUSY for each refresh.
7. Print one `result=` line. The redraw stays off until `kernel reboot cold`, because the
   controller lost the settings of the driver.

The test reads BUSY without a pause for the first edge, because the pulse after a reset is only
0.33 ms.

| Result | Condition | Examine |
|---|---|---|
| `busy_open` | BUSY follows the pull resistor | BUSY line, VCC, GND |
| `busy_stuck` | BUSY is high for the full time limit | BUSY line |
| `no_answer` | BUSY is never high | VCC, GND, RST (must be 3.3 V) |
| `no_reset` | BUSY is high after 0x12, but not after the pulse on RST | RST line |
| `no_command` | BUSY is high after the pulse on RST, but not after 0x12 | DIN, CLK, CS, DC |
| `no_data` | BUSY is high for 1 s or more after 0x22 0xc0, 0x20 | DC line, CS and DC interchanged |
| `no_refresh` | a refresh is shorter than 200 ms | DIN, CLK, CS, DC, supply |
| `ok` | all steps are satisfactory | the image on the panel |

## Console (Zephyr shell)

| Command | Function |
|---|---|
| `rk status` | address, key set yes/no, counter, interval, sensors, last values, time source (hub or RTC), PCF8563 reads/writes, e-paper refreshes |
| `rk key <32 hex characters>` | set the key (from `node add` on the hub) |
| `rk interval <s>` | set the measurement interval |
| `rk send` | measure and send now |
| `rk selftest` | AES-CCM against the BTHome example |
| `rk display on\|off` | display and time reply on or off (saved) |
| `rk battery on\|off` | battery measurement on or off (saved) |
| `rk seconds on\|off` | display each second or each minute (saved) |
| `rk capacity <mAh>` | capacity of the cell (saved) |
| `rk iaq ulp\|lp\|save` | BSEC sample period 300 s or 3 s (saved, restart), save the BSEC state now |
| `rk lcdtest white\|black\|stripes\|drv\|resume [rev] [cslow]` | Sharp display diagnosis (only with `sharp_lcd` in the devicetree): raw commands past the driver (`drv`: through the driver); stops the redraw until `resume` |
| `rk epdtest` | e-paper test with a result line (see "Display test"); stops the redraw until a restart |
| `rk epdpartial <n>` | n fast refreshes of the current picture with a small change, to find pale text and ghost images |
| `i2c scan i2c@c8000` | devices on the sensor bus (Zephyr I2C shell) |

## Test

- Host test of the shared code: `../protocol/test.sh`. Host test of the node logic (battery
  percent, display time): `tools/test_host.sh`.
- Device: `rk status` shows the values. The hub shows the node values with the correct
  counter. A packet with a changed byte is refused by the hub (MIC).
