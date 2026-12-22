# Hub firmware - plan

Status 2026-11-26: M0 to M4 complete and tested on the CrowPanel 5.79 (see "Milestones"),
also intervals, Carbon, syslog and the crash handling. The hub is in `hub/` of the repository
`raumklima` since 2026-11-26. The system plan (nodes, roles, KNX) is in `../../docs/plan.md`.
Open from M4: visual check of the panel (orientation, seam), key test, NTP fallback test
(option 42 off).

## Decisions (2026-11-16)

- Repo `raumklima-hub`, GitHub account `miesi`, MIT license, English only. (2026-11-26: the
  repository is now `raumklima`, the hub is in `hub/`.)
- Graphics: LVGL 9, 1 bpp rendering, full-frame render (`LV_DISPLAY_RENDER_MODE_FULL`).
- Pages switched with the rotary switch: overview, network, one page per sensor, system.
- Display refresh once per minute; time without seconds, uptime in minutes.
- Time zone: CET/CEST (`CET-1CEST,M3.5.0,M10.5.0/3`, changed 2026-11-17 from UTC), shown as
  `%Z`; ISO offset on the time page.
- IPv6: link-local filtered out, at most 2 addresses shown, "+" if there are more.
- WLAN: WPA2/WPA3 personal only. Build-time defaults from the git-ignored `wlan.config`.
- BME680 with BSEC2 now; BSEC binaries fetched at build time, never committed.
- BME680/BME690 are never used together, same for SHT40/SHT45 (SHT45 if the budget allows).
  BME680, BME688 and BME690 are told apart by the variant ID register 0xF0.
- 2026-11-17: NTP fallback is the DNS name `ntp.1und1.de` instead of the address literals
  212.227.123.5 and 2001:8d8:fe:123::5 from the spec: a public firmware must not pin an
  operator's server address. Consequence: the fallback needs DNS from DHCP.

## Why

The room climate hub (see the spec "Raumklima-Sensorhub", 2026-11-06) needs one firmware for
several boards and sensor sets. The first board is the Elecrow CrowPanel 5.79" e-paper
(ESP32-S3 N8R8) with a BME680 and a BH1750. Later builds add SCD41, SHT40/SHT45, BME690 and
1-Wire temperature probes behind a DS2484. The skeleton must take those sensors without
restructuring, and every device-specific value must come from NVS, not from the build.

## What - scope of milestone 1 (this skeleton)

On the CrowPanel 5.79", show on the e-paper:

- date and time in UTC, the time zone string, NTP sync state and source
- BH1750: illuminance in lx
- BME680: temperature, relative humidity, pressure, gas resistance (raw, no IAQ yet)
- WLAN: connected yes/no, SSID, RSSI in dBm
- IPv4 address (DHCP, with hostname option 12)
- IPv6 address (SLAAC; global and link-local)
- uptime

Time: SNTP. NTP servers from DHCP option 42; without option 42 use `ntp.1und1.de`.
A server set on the console overrides both (as in the spec).

Configuration: serial console on UART0 (CH340C), values stored in NVS.

Out of scope for milestone 1: Carbon, syslog, OTA, BSEC/IAQ, charts, LED traffic light,
Bluetooth, power-fail handling. The structure below leaves room for each of them.

## How

### Layout of hub/

The layout as it is on 2026-11-26 (the first plan of 2026-11-16 had some other names):

```
hub/
  CMakeLists.txt              # project; espcoredump log level (see "Crashes and hangs")
  sdkconfig.defaults          # PSRAM, lwIP (DHCP NTP, IPv6), console, watchdogs, core dump
  partitions.csv              # OTA-ready, 1 MB coredump
  main/app_main.c             # init order only, no logic
  components/
    board/                    # pin map, power rails, keys, LED
    appcfg/                   # typed settings in NVS with defaults
    core/                     # app events, sched.h (interval boundaries)
    netmgr/                   # WLAN STA, DHCPv4 hostname, SLAAC, link state, DNS checks
    timesync/                 # SNTP, DHCP option 42, fallback server, sync state
    i2cbus/                   # two i2c_master buses, scan
    onewire/                  # 1-Wire ROM IDs, names in NVS
    sensors/                  # driver interface, registry, polling task
      drivers/                # bh1750 bme68x_bsec bme69x bsec_glue ds2484 scd4x sht4x
    bosch_bme68x/             # Bosch SensorAPI and BSEC2 (fetched) or BSEC3 (local)
    metrics/                  # last value and interval windows for each metric
    carbon/                   # Graphite plaintext sender, PSRAM buffer
    netlog/                   # syslog client (RFC 5424), PSRAM ring
    health/                   # supervisor, crash history, safe mode, core dump report
    coredumpd/                # HTTP port 80 with the core dump, only while there is one
    knx/                      # KNXnet/IP routing: send (primary), listen, DPT 9; host test
    epd/                      # e-paper driver (SSD1683 x 2)
    ui/                       # LVGL pages, fonts
    console_cmds/             # esp_console commands
  docs/
  tools/                      # build.sh, mkfont.py
```

Rule: components talk through `esp_event` (custom event base) and `metrics`, not through each
other's internals. The UI never calls a sensor driver; it reads `metrics` and `netmgr`/`timesync`
status structs.

### Sensor driver interface (the part that must scale)

```c
// one instance per physical sensor found on a bus
typedef struct sensor_driver {
    const char    *model;          // "bme680", "sht45", "ds18b20"
    const uint8_t *i2c_addrs;      // candidate addresses for probing
    size_t         n_addrs;
    uint32_t       period_ms;      // poll period
    esp_err_t (*probe)(i2c_master_bus_handle_t bus, uint8_t addr, void **ctx);
    esp_err_t (*read)(void *ctx, metric_sink_t *sink);   // emits 0..n metrics
    void      (*deinit)(void *ctx);
} sensor_driver_t;
```

- The registry probes every known driver at boot (and on console `sensors rescan`).
- A driver can emit several metrics: the BME68x emits 4, the DS2484 emits one per DS18B20 ROM ID.
- Metric key = `<instance>.<quantity>_<unit>`, e.g. `bme680.temperature_c`, `bh1750.illuminance_lx`,
  `ds18b20_28ff4c1a.temperature_c`. Instance names default to the model and can be renamed on
  the console (`sensor name ...`, `onewire name ...` from the spec).
- When several sensors measure the same quantity, `metrics` publishes a primary value per
  quantity by priority: temperature/humidity SHT4x > BME6xx > SCD41, pressure BME6xx.
  The SCD41 gets pressure compensation from the BME6xx (spec: `set_ambient_pressure`).
- I2C errors are counted per device (self-monitoring metrics from the spec).

I2C addresses - conflicts decide which combinations are possible on one bus:

| Sensor | Address(es) | Status |
|---|---|---|
| BH1750 | 0x23 (ADDR low), 0x5C (ADDR high) | ASSUMPTION, from datasheet memory - verify |
| BME680 / BME690 | 0x76 or 0x77 (SDO pin) | ASSUMPTION, verify |
| SCD41 | 0x62 fixed | ASSUMPTION, verify |
| SHT40 / SHT45 | 0x44 for the -AD1B variants, 0x45 for -BD1B, 0x46 for -CD1B | ASSUMPTION, verify |
| DS2484 | 0x18 fixed | ASSUMPTION, verify |

Consequence: SHT40 and SHT45 together need different address variants, BME680 and BME690
together need one on 0x76 and one on 0x77. If that is not possible: second I2C bus (ESP32-S3
has two controllers).

### Limits and 1-Wire data model

- I2C: at most `CONFIG_HUB_SENSORS_MAX` (default 8) sensor instances. More found: error in the
  log with the ignored addresses, `WARNING` in `show status`, "! n sensor(s) over limit" on the
  overview; the sensors found first (registry order, then address order) keep working.
  Tested 2026-11-16 with the limit set to 1 (BME680 kept, BH1750 at 0x23 reported).
- Metrics: at most `CONFIG_HUB_METRICS_MAX` (default 64) keys. A new key in a full table takes
  the slot of the oldest stale metric (renamed or removed probe); without one it is dropped:
  error in the log, "metrics full" warning in `show status` and on the overview while it lasts.
  Tested 2026-11-17 with the limit set to 23 (= keys in use): renaming a 1-Wire probe dropped
  the new key (error, warning); 60 s later it replaced the stale old key and the warning cleared.
- DS2484 (fixed address 0x18): up to `OW_MAX_DEVICES` = 8 devices on its 1-Wire bus.
  Each device = 64-bit ROM ID (shown as 16 hex digits, family code first) plus an optional
  name set on the console (`onewire name <rom> <name>`, `[a-z0-9_]`, max 15 chars, saved in
  NVS at once, up to 16 names so spare probes keep theirs). The name is the metric instance:
  `<name>.temperature_c`; unnamed probes use `ow_<rom>`.
- 9 or more devices: the search keeps counting up to 32, then error "n 1-Wire devices found,
  max 8 - using the first 8" (log, console, display); the first 8 in search order are used.
  Search order is deterministic (ROM bit order), so the same probes win after every reboot.
- `onewire selftest [n]` runs the search on a simulated bus with n devices and checks CRC-8
  against the Maxim AN27 example ROM. Tested 2026-11-16 with n = 0, 3, 8, 9, 40: PASS.
- DS2484 driver: command set from the Linux ds2482 driver (Analog Devices datasheets were not
  reachable). Tested 2026-11-16 with 2 DS18B20: search, conversion, CRC ok.
- SHT4x and SCD4x drivers follow Sensirion's embedded-i2c-sht4x / -scd4x (BSD-3) command
  tables; BME690 uses Bosch's BME690_SensorAPI. All tested 2026-11-16 on the CrowPanel.
  BME690 IAQ with BSEC3 3.3.0.1 from third_party/bsec3 (git-ignored), tested 2026-11-17.
  BSEC2 and BSEC3 export the same symbols: one per build; BSEC3 if present, else BSEC2.
- SCD41: pressure compensation, offset auto against SHT4x (tested: 4.00 -> 4.89 C, then
  reset), FRC with 3 min / 40 ppm stability check (refusal tested; a real FRC was NOT run
  indoors on purpose), fresh-air session on BOOT long press, ASC target = outdoor value.
  FRC plausibility (measured mean within 150 ppm of the target unless `force`) and the session
  window tested 2026-11-17 indoors at about 1450 ppm: `scd41 frc 430` was refused by the
  plausibility check at 65 s uptime; a session started with a full window restarted at 1/36
  readings and, stable after 3 min, was refused (1443 ppm measured, target 430). No FRC ran.

### SCD41 incident 2026-11-17

- Fresh-air FRC 2026-11-16 23:52 UTC, 430 ppm, correction +31 (plausible: indoor at an open
  window read 396 ppm). Next morning: CO2 0 ppm with valid CRC, T/RH plausible; self test
  0x0004 at 06:50 UTC (also after a reboot, which does not cut the sensor supply).
- About 07:20 UTC it read ~1450 ppm again; 08:xx: self test 0x0000, periodic 1226 ppm,
  single shot 1244 ppm. What happened in between is not known (power cycle by the user?).
- Sensirion (testing guide 2021-01, p. 15): a self test result other than 0 means a sensor
  malfunction OR an unstable or insufficient supply. No public decoding of 0x0004 found.
- Candidates, none proven: condensation (cold outdoor air, then a warm room; datasheet: non-
  condensing only), supply (peak 175/205 mA at 3.3 V, <= 30 mV variation from other loads,
  separate LDO recommended - here shared 3.3 V with ESP32 WLAN and e-paper via a STEMMA hub).
- Firmware consequences: readings < 300 ppm are a fault, not data; debug commands in 'scd41'.
- Later the same day (after Thomas' power cycle ~07:00): good for about 1 h, then again mostly
  0 ppm with single plausible readings (~537 ppm), self test 0x0004. WLAN radio off for 2 min:
  still only zeros (18 / 24 / 18 readings on/off/on) - WLAN load is not the (only) cause.
  power_down/wake_up does not recover it; only cutting the supply did, for about an hour.
- Health check (changed 2026-11-17 evening: only on implausible readings, at most every 30 min;
  first: every 30 min regardless): self test,
  on failure power_down/wake_up + second self test, logged ('scd41 health'), counters in NVS.
  Runs as a state machine, so the BME690/BSEC 3 s cadence is not disturbed (BSEC needs
  +-6.25 %, Integration Guide 3.2). Conflict: Sensirion's ASC assumes at least 4 h of
  uninterrupted measurement at a time (datasheet 3.7); a check every 30 min stops that.
- The self test is not a reliable indicator: 2026-11-17 20:46 it returned 0x0000 while the
  sensor was giving 0 ppm readings in between plausible ones.
- Isolation tests 2026-11-17 evening (SCD41 alone on bus 2, other sensors and hub on bus 1):
  a) 3.3 V from the header: CO2 0 ppm from the first reading on (11 of 11 in 60 s);
  b) own supply, 2 alkaline cells 2.74 V, common GND: 23 of 23 readings 0 ppm in 120 s,
     self test 0x0004, single shot 0 ppm; T and RH plausible in all cases.
  Correction (same evening): Thomas' multimeter showed the cells dropping 2.74 -> 2.70 V every
  few seconds, i.e. with each measurement. A multimeter averages; the real dip during the
  175-205 mA peak is larger, likely above Sensirion's 30 mV limit. So test b) does not separate
  "supply" from "sensor". Ruled out: hub, wiring, the other sensors. Open: supply vs. sensor.
  Next: a clean 3.3 V from a separate LDO (with its own input), common GND. PIM587 has its own I2C pull-ups to its supply (bus 2 idle 1/1).
  Note: with 3 cells (4.23 V) and common GND the pull-ups would put SDA/SCL above the ESP32-S3
  GPIO limit - only supplies <= 3.3 V for a sensor on these pins.
- Second I2C bus (IO15/IO16, header pins 3 and 18) to run the SCD41 apart from the other
  sensors and the hub. Sensors are probed on both buses; duplicate instance names get "_2";
  SCD4x and DS2484 are single-instance (a second one is reported, not driven).
- Pull-up check at boot: gpio_reset_pin() enables the internal pull-up, so an open pin read 1.
  Now the line is discharged first; tested: bus 1 = 1/1, open bus 2 = 0/0.
- Supply measurement: the ESP32-S3 has no internal supply channel (soc_caps); GPIO9 on the
  header is ADC1 channel 8, continuous ADC up to 83.3 kHz, 12 bit. Needs a divider.

### Networking

- `esp_netif` default WLAN STA. Hostname from NVS (`set hostname`) via
  `esp_netif_set_hostname()` before DHCP starts, so it goes into option 12.
- IPv6: `esp_netif_create_ip6_linklocal()` after association, global address via SLAAC
  (`IP_EVENT_GOT_IP6`). DHCPv6 off. ASSUMPTION: lwIP forms the SLAAC address from EUI-64 (no
  privacy extensions), so the address is stable - check on the device.
- DNS servers from DHCP. RSSI via `esp_wifi_sta_get_ap_info()`, refreshed every 10 s.
- Reconnect with backoff; count reconnects (self-monitoring).

### Time

- `esp_netif_sntp` with `CONFIG_LWIP_DHCP_GET_NTP_SRV=y`. Fallback `ntp.1und1.de` as the configured
  entry; DHCP option 42 replaces it when present.
  The exact replace semantics of lwIP must be tested with and without option 42 (test 3 below).
- `TZ` from NVS, default `CET-1CEST,M3.5.0,M10.5.0/3`. Verified with `show tz` 2026-11-17:
  switches 2027-03-28T01:00Z and 2027-10-31T01:00Z (last Sundays, EU rule). `set tz` only calls `tzset()`;
  SNTP keeps its servers. Tested 2026-11-17: after `set tz CET-1CEST,M3.5.0,M10.5.0/3` the
  source stayed DHCP (192.168.178.1), the clock showed CET.
- Server names from the console live in static storage: lwIP keeps only the pointer and
  resolves the name on every request.
- The UI shows "not synced" until the first sync; no fake 1970 time on screen.
- Found 2026-11-26 (VERIFIED: KNX boundary writes at the Mac 4.2 s after the boundary, Mac
  clock +0.6 ms against ntp.1und1.de): after the first sync after a boot the clock was
  approximately 4 s behind. The second sync (after a Wi-Fi reconnect) recorded
  `offset_ms=4029.5`. ESP-IDF 6.1.1 lwIP has `SNTP_COMP_ROUNDTRIP 0` and
  `SNTP_CHECK_RESPONSE 0` (VERIFIED: `lwip/src/include/lwip/apps/sntp_opts.h`, no override
  in the ESP port). Thus lwIP sets the transmit time of the server without a correction for
  the time on the network. It also accepts a reply to an earlier request.
- Carbon history 2026-11-18 to 2026-11-26 (VERIFIED: `hub.ntp_offset_ms`, 7259 points): median
  2 ms, steps of 232 ms, 260 ms and 4029 ms.
- Correction 2026-11-27: `SNTP_CHECK_RESPONSE=2` and `SNTP_COMP_ROUNDTRIP=1` for the lwIP
  component (`CMakeLists.txt`). lwIP does not correct a step of more than about 34 years
  (VERIFIED: `lwip/src/apps/sntp/sntp.c`, `sntp_process()`). The first sync of a boot starts
  from 1970, thus it has no correction. Thus `timesync.c` sends a second request 1 s after
  the first sync.
  Each sync records the servers. A step of more than 500 ms gives the warning
  `event=clock_step`.
- Test 2026-11-27 with `tools/clock_check.py` (reset, first sync, `show time` against the Mac
  clock, Mac clock -1 to -2 ms against ntp.1und1.de). The serial line adds approximately
  15 to 25 ms, thus "-15 to -25 ms" is the same time (VERIFIED):
  - Before the correction, 5 boots: -11 to -17 ms. The 4 s step did not occur again.
  - After the correction, 5 boots: -15 to -23 ms after the second sync. In one boot the first
    sync was 2185 ms incorrect. The second sync corrected it and gave `event=clock_step`. In a
    different boot the first sync was 32.5 ms incorrect.
  - ASSUMPTION: the reply to the first request after the Wi-Fi connection sometimes comes
    some seconds late. The cause is not known. The correction makes it unimportant.

### Derived values

- Dew point from the SHT4x (Magnus, Sonntag 1990: a = 17.62, b = 243.12 C) as
  `<sht>.dewpoint_c`; warning when any temperature metric is within 1 K of it. Tested with
  the margin set to 12 K: the colder DS18B20 (21.9 C, dew point 14.2 C) was reported.
- DNS watch: names used for NTP (later Carbon) resolved every 5 min and after new addresses.

### Display

- 1-bit framebuffer 800 x 272 in PSRAM (27.2 kB), SPI2 at IO11/IO12, CS/DC/RST/BUSY 45/46/47/48,
  panel power IO7.
- Refresh policy: partial refresh once per minute (time has minute resolution on screen), a
  full refresh every N partial refreshes against ghosting (N configurable, start at 30),
  immediate partial refresh on WLAN connect/disconnect and NTP sync.
- Fonts: see open question about LVGL vs. own minimal renderer.

### Partition table (8 MB flash)

| Name | Type | Size | Why |
|---|---|---|---|
| nvs | data/nvs | 24 KB | settings, BSEC state later |
| otadata | data/ota | 8 KB | OTA from v2 on, no repartition later |
| phy_init | data/phy | 4 KB | |
| ota_0 | app | 3 MB | |
| ota_1 | app | 3 MB | |
| coredump | data/coredump | 1 MB | crash dump incl. DRAM and used PSRAM heap (~0.4 MB measured) |
| storage | data/littlefs | 896 KB | unused - buffers stay in RAM (flash wear) |

Until OTA exists, `ota_0` is flashed over USB like a factory partition.

### Console (milestone 1 subset)

| Command | Effect |
|---|---|
| `help` | list commands |
| `show status` | IPs, SSID, RSSI, DHCP lease, NTP state/server/offset, sensors, uptime, reset reason, heap |
| `show config` | NVS settings, WLAN key masked |
| `set wifi <ssid> <psk>` | WLAN credentials - missing from the spec, needed for v1 |
| `set hostname <name>` | |
| `set tz <posix>` | default `CET-1CEST,M3.5.0,M10.5.0/3` |
| `set ntp <server> [<server>]` / `set ntp dhcp` | override / back to DHCP + fallback |
| `i2c scan` | addresses on the bus |
| `sensors` / `sensors rescan` | detected sensors and last values |
| `save` / `reboot` / `factory-reset` | |

The command names follow the spec so later commands (`set carbon`, `onewire scan`, `scd41 frc`)
fit in.

### Milestones and tests

Each milestone ends with a test on the device that a third person can repeat.

1. **M0 - builds and boots.** `idf.py build flash monitor` works, boot log shows octal PSRAM
   8 MB, console prompt, `show config` prints defaults.
   Test: cold start, `help`, `factory-reset`, reboot.
2. **M1 - network.** `set wifi`, DHCP with hostname, SLAAC.
   Test: hostname visible in the FritzBox lease list; `ping` IPv4 and IPv6 from the Mac;
   `show status` addresses match the router.
3. **M2 - time.** Test A: DHCP without option 42 -> server `ntp.1und1.de`
   in `show status`. Test B: with option 42 -> that server. Test C: `set ntp` overrides both.
   Clock compared with `date -u` on the Mac, deviation < 1 s.
4. **M3 - sensors.** `i2c scan` shows BH1750 and BME680; `sensors` shows plausible values
   (lux changes when covering the sensor; BME680 pressure within a few hPa of a weather station).
   Pull a sensor during operation: error counter rises, no crash, value marked stale.
5. **M4 - e-paper.** Full refresh, then partial refresh; status screen with all fields above.
   Test: one hour of operation, no ghosting visible, time correct at minute boundary.
6. **M5 - robustness.** Task watchdog, reset reason and uptime on screen and console, WLAN
   off/on at the router recovers without reboot.

### Intervals, Carbon and syslog (2026-11-18)

Decisions (Thomas):
- Sensors with a mandatory cadence keep it: BSEC 3 s (VERIFIED: config `*_33v_3s_4d`, Integration
  Guide: +-6.25 %), SCD41 periodic 5 s (ASC, FRC and T offset depend on the mode). Explained in
  `set interval`.
- No own sensor interval: sensors without a cadence are read once per min(display, Carbon), in
  one cycle that ends 100 ms before the boundary. Lead = longest of the last 8 measured cycles
  (the first cycle after boot, with the 1-Wire search, does not count) + 100 ms.
- Display and Carbon interval 10..3600 s, default 60/60, aligned to UTC multiples. An interval
  shorter than the read cycle is refused; one not a multiple of the other gets a friendly note.
- Display shows the mean of the interval; Carbon gets mean plus min/max where an interval held
  more than one reading. That is always the case for the cadence sensors, for the others only
  if display < Carbon.
- Syslog lines: subsystem (ESP_LOG tag) as MSGID and at the start of the message, then
  key=value, like the queue ID in Postfix logs.
- First step plain text (Carbon TCP, syslog UDP/TCP).

Test receivers: go-carbon (VERIFIED: commit 54407c0a, built from ../go-carbon) and Homebrew
rsyslog 8.2610.0, both as user processes, `tools/receivers/`.

TLS / client certificates (for a later step):
- Syslog: possible. RFC 5425; rsyslog's gtls driver (in the Homebrew build; ossl is not)
  supports `StreamDriver.AuthMode="x509/name"` with `PermittedPeer` - VERIFIED in a live test:
  no client certificate and a wrong name were refused, the right one accepted. With TLS 1.3 the
  refusal comes after the handshake, so the client cannot use "handshake ok" as success.
- Carbon: go-carbon's plaintext TCP receiver has no TLS at all (VERIFIED: `receiver/tcp/tcp.go`,
  `net.ListenTCP`). Needs a TLS terminator with client certificate check in front (stunnel,
  HAProxy - ASSUMPTION, not tested) or the WireGuard tunnel from the spec.
- ESP side: esp-tls takes a client certificate and key (VERIFIED: `clientcert_buf`,
  `clientkey_buf` in `esp_tls.h`). The key would sit readable in flash/NVS: protecting it
  (flash/NVS encryption or the DS peripheral) needs eFuses, which this project never burns.
  Anyone with the device and a USB cable can read the key - the certificate identifies the
  device, it does not prove that nobody copied it.

Buffers: RAM only (Thomas, 2026-11-19): may be lost on reboot, flash cells have few write
cycles. Receivers down, VERIFIED on the device 2026-11-19: Carbon buffered 32 batches
(116 KB, "Connection reset by peer" once a minute) and sent all 33 in one go when go-carbon
came back, with the original timestamps. Syslog over UDP reported `sent 100, errors 0` while
rsyslog was down - the lines were lost; buffering needs TCP (planned together with the client
certificate).

Open: in that run the `hub.*` self metrics are missing for 21:49 UTC while the sensor values of
the same batch are there - `publish_self()` did not run before that window was closed. Cause
not found yet (ASSUMPTION: the sensor tick and the Carbon boundary of the carbon task fell
apart once).

### Crashes and hangs (2026-11-19)

Decisions (Thomas): a hung task is aborted at once after 2 x interval + 30 s; core dump with
DRAM; syslog warning with a summary after the reboot; safe mode after 3 crashes in 10 minutes;
the crash test commands stay in the firmware.

Hardware (VERIFIED, IDF v6.1.1 sources): two timer group watchdogs (interrupt and task
watchdog), the RTC watchdog (own clock; also guards the panic handler, 10 s,
`esp_system/port/panic_handler.c`) and the analog super watchdog - fed by setting
`RTC_CNTL_SWD_FEED` (bit 29 of `RTC_CNTL_SWD_CONF_REG`), but the bootloader turns on its auto
feed (`bootloader_esp32s3.c`), so it is no app watchdog. The watchdog hardware does not dump
memory; the panic handler that its first stage starts writes the core dump. A final stage
hardware reset, brownout and power loss leave no dump, only the reset reason.

Design:
- `health_register()` / `health_alive(id, interval)` in each task loop; the supervisor (priority
  10, itself on the task watchdog) checks once a second and calls `esp_system_abort("stall:
  <task>")`. Not watched: console and keys (they block on input by design).
- RTC_NOINIT state with a check word: boots, crashes, run time of the last 3 crashed runs, the
  task of a supervisor abort. Crash = reset reason panic, interrupt/task/other watchdog, CPU
  lockup. Any other reset clears the history (also esptool's reset when reading the dump).
- Safe mode: `sensors_start()` creates its locks but probes nothing and starts no task; the
  display is not started (the e-paper keeps its last picture).

Found on the device (VERIFIED, each by a `crash` test):
- `CAPTURE_DRAM` copies every used heap block, PSRAM included: 2.6 MB with the Carbon buffer on
  the heap, "Not enough space". Fix: big buffers static in PSRAM (`EXT_RAM_BSS_ATTR`), not in the
  dump; dump 0.36 MB, partition 1 MB. The IDF doc says PSRAM data is not dumped - true for
  `.ext_ram.bss`, not for the heap.
- Debug log level made the dump code print ~800 lines at 115200 baud; the 10 s RTC watchdog of
  the panic handler cut the dump (bad CRC). Fix: espcoredump compiled with info level
  (`CMakeLists.txt`). Dump now written in 0.85 s.
- Core dump stack: 280 of 1792 bytes left; now 2560.
- A busy loop in an unpinned task of low priority (console, 2) did not trigger the task
  watchdog in minutes (ASSUMPTION: the scheduler moves it between the cores, both idle tasks
  still run). The test `spin` therefore runs pinned to core 1 (watchdog after 10 s); watched
  tasks are caught by the supervisor either way.
- Interrupt watchdog panic: no dump - the heap walk of `CAPTURE_DRAM` takes the heap lock, the
  pending interrupt fires again ("Re-entered core dump!", backtrace in `heap_caps_walk`). 3000 ms
  instead of 800 ms did not help; left at the default.
- `esp_core_dump_get_summary()` gives a garbage PC and a corrupted backtrace after an abort or a
  watchdog; the syslog line leaves them out then. `esp-coredump info_corefile` shows the full
  stacks (stall test: `sensors_task` - `poll_one` - `xQueueSemaphoreTake` on the bus lock).

Open: fetching the dump over the network (HTTP on the device, or mail) - to be decided.

### Core dump over HTTP and safe mode screen (Thomas, 2026-11-26)

- `coredumpd` starts the HTTP server on port 80 only while a valid core dump is in flash.
  `GET /coredump?token=<token>` returns the raw partition data. The token: 16 hex characters
  (64 bits) from the hardware RNG before the radio starts (`bootloader_random_enable()`), new
  for each boot. It is in the syslog line `event=coredump_http` (a separate line: the summary
  line is near the 216 byte limit of netlog), in `coredump` and on the system page.
  `coredump erase` posts `APP_EVENT_COREDUMP_ERASED`, the server stops.
- Safe mode: the normal UI task does not start. One task waits up to 30 s for IPv4, shows one
  static screen and ends. If the display code causes the crashes, it gets one chance to crash,
  not one each minute.

Test 2026-11-26 on the CrowPanel (VERIFIED):
- No dump: `curl` to port 80: "Couldn't connect to server".
- After `crash panic`: no token or a wrong token 403, other path 404, the right token 200 with
  365664 bytes in 0.63 s over IPv4 and over IPv6 (same SHA-1). `esp-coredump info_corefile`
  shows the stack of the crash test. The token of the previous boot gets 403.
- `coredump erase`: `event=stopped`, port 80 closed again.
- 3 crashes in 122 s of run time: safe mode, screen after 8 to 10 s, download works. `screen 3`:
  "SAFE MODE" and five text lines, the URL ends at x = 654 of 792.
- Found: `font_dejavu_bold_72` has digits only (`tools/mkfont.py`, `DIGITS_ONLY`); the title
  uses `font_dejavu_bold_32`.

### KNX (2026-11-26)

Design, facts and test results: `../../docs/plan.md`, section "KNX". In the hub:
- `knx_proto.c`: DPT 9, frames, search - plain C, host test with calimero values.
- `knx.c`: group address table in NVS (namespace `knx`, saved at once), a task with one UDP
  socket (multicast join, also unicast), send queue with 200 ms gap, a new metrics window
  `METRICS_WIN_KNX`, answers to GroupValueRead (primary only), counters for Carbon
  (`hub.knx_*`).
- Found: the first boundary logic planned the boundary again in each pass from "now" and
  never fired (80 ms after a boundary, the next one is already the following boundary). Now
  the task plans a boundary once and waits for it.
- Test 2026-11-26 with unicast (`knx test-target`) and with multicast in the test network
  (no KNX router there): read, reply, boundary writes, listen values. Results:
  `../../docs/plan.md`, section "KNX". This hub has the address 1.2.30.

### BME280 (2026-12-04)

- Driver `components/sensors/drivers/bme280.c` with the Bosch BME280 SensorAPI (BSD-3,
  `components/bosch_bme280`, downloaded at build time and checked with SHA256). Settings of
  the datasheet for weather monitoring: forced mode, oversampling x1, filter off (VERIFIED:
  BST-BME280-DS002 rev 1.23, table 7). Chip ID 0x60; a BMP280 (0x58) gives a warning.
- Test 2026-12-04 (VERIFIED, `show status`): BME280 at 0x77 as `bme280_b`, BME690 at 0x76:
  23.26 / 23.62 degrees C, 43.80 / 45.27 %, 1019.57 / 1019.50 hPa.

### Radio protocol v0 on the hub (2026-12-04)

- `components/rkproto` compiles `../../protocol` (shared with the node). AES-CCM through the
  PSA API of mbedTLS 4.1.1.
- Found: with a wrong MIC, `psa_aead_decrypt` clears the whole output buffer that it gets
  (VERIFIED: `tf-psa-crypto/core/psa_crypto.c`, `memset(plaintext, 0, plaintext_size)`). The
  first version gave 64 bytes as the size of a 16 byte buffer. The console task crashed
  (double exception, core dump without a backtrace). Now PSA writes into its own buffer.
- `node selftest`: the vector of bthome.io/encryption through PSA. Result 2026-12-04: ok,
  approximately 2 KB stack.

### Sensor nodes (2026-12-04)

- `components/nodes`: NimBLE extended scanning (passive, observer only, 50 ms of each 100 ms),
  node registry in NVS (namespace `nodes`), queue to a task that decrypts (PSA), checks the
  counter and publishes the metrics. Silence: warning after 10 min, alarm after 30 min
  (syslog `event=node_silent`). Plain C parts with a host test
  (`components/nodes/nodes_logic.c`).
- Console: `node add|key|del|list|scan|selftest`.
- NimBLE shows extended advertising reports only with `CONFIG_BT_NIMBLE_EXT_ADV=y`
  (VERIFIED: `ble_gap.h`, `#if MYNEWT_VAL(BLE_EXT_ADV)`).
- Memory (VERIFIED, `show status`): internal heap free 117 KB without Bluetooth, 13.5 KB with
  NimBLE in internal memory, 50 KB with `CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y` and
  `CONFIG_BT_CTRL_BLE_MAX_ACT=2`.
- Test 2026-12-04 (VERIFIED): node `xiao1` (XIAO nRF54L15, SHT45, 2 DS18B20) at -76 dBm. The
  hub shows `xiao1.temperature_c`, `xiao1.humidity_pct`, `xiao1_ow1.temperature_c`,
  `xiao1_ow2.temperature_c`, RSSI and counter.
- Display (2026-12-05): one page for each node after the sensor pages (values; address,
  state, last packet, RSSI, counter, losses). The overview warning line shows node warnings
  and alarms (`nodes_warnings()`).
- Layout object (protocol, 2026-12-05): `nodes_metrics()` gives each value its sensor
  (`<name>`, `<name>_bme280`, `<name>_bme680`, `<name>_ow1`...). Host test in
  `components/nodes/test`.
- `node window <10..100>`: scan window in % (RAM only) for the loss test.
- Sensor removed from a node (Thomas, 2026-12-16): before, the values of a removed sensor
  stayed on the node page ("(old)") until a restart of the hub. `metrics` does not delete a
  key; it gives the slot of a stale key to a new key only when the table is full (VERIFIED:
  `metrics.h`). Now:
  - For each node, the hub keeps the keys of its metrics (at most `NODES_KEYS_MAX` = 16) and
    counts the accepted packets without each key in sequence.
  - A key that is not in 5 accepted packets in sequence (`NODES_DROP_AFTER`) is deleted with
    `metrics_remove()`. It goes from the node page and from Carbon. Log: `event=metric_removed`.
  - Not counted: repeats of a packet, refused packets (MIC, old counter), packets with a
    layout error. RSSI and counter are not in the list (each packet has them).
  - A value with "no value" in the packet gives no metric (protocol/README.md); after 5 such
    packets the key is also deleted. It comes back with the next valid value.
  - After a restart of the hub, the list is empty: keys of removed sensors that the hub did not
    receive since the restart are not in `metrics`.
  - Host test: `nodes_keys_update()` in `components/nodes/test/test_nodes_logic.c`.
  - Test 2026-12-16 (VERIFIED): `bad` (BME680, battery), 7 packets in 400 s, no key deleted;
    internal heap free 31.6 kB as before (`s_nodes` is in PSRAM now). Not tested on the
    hardware yet: the deletion itself (pull a sensor of a node for more than 5 packets).

### Carbon `event=late` (2026-12-05)

- Cause after a restart (VERIFIED: syslog 2026-11-27 10:57:14 start, 10:57:23 first time sync,
  10:58:14 `late_ms=14316`): Carbon planned its first boundary with the clock before the
  first time sync and did not plan again. Now Carbon plans again on each
  `APP_EVENT_TIME_SYNCED` (as KNX and the sensors). Test 2026-12-05: no `late` in 150 s and in
  100 s after a start.
- Late messages of 1 s to 2 s during operation (syslog 2026-11-28/29): not explained. The NTP
  offset at these times was 2 ms to 4 ms. `event=late` now also records `planned_ms`,
  `waited_ms` and `flush_ms`.
- 2026-12-05: BME690 (bus 1, 0x76) and BME280 (bus 2, 0x76) on separate buses. On the same bus
  at the same address they answered together: chip ID 0x60, BME280 with 83 degrees C and
  1100 hPa, no BME690. After the change (VERIFIED): BME690 1018.95 hPa, BME280 1018.73 hPa,
  node BME280 1019.05 hPa.

### Time reply to the nodes (2026-12-05)

- Spec: `../../protocol/README.md`, "Time reply". The hub is now observer and broadcaster
  (`CONFIG_BT_NIMBLE_ROLE_BROADCASTER=y`), one extended advertising set (instance 0, public
  address, 100 ms, 1 s). Controller activities: scan + 1 advertising set =
  `CONFIG_BT_CTRL_BLE_MAX_ACT=2`.
- Only the primary hub with a time sync replies, once for each new counter of a node with
  layout bit 15 ("wants time"). A reply to another node stops the running one (one set).
- First version (replies to all nodes, 2 s): in 5 min the hub received 18 of 36 packets (before:
  25 of 30 in 10 min), no measurement lost. Thus now: replies only on request, 1 s.
- Test 2026-12-05, 10 min, replies only to `bad`, 1 s (VERIFIED): `balkon` 29 of 33 packets
  (88 %), `bad` 19 of 30 packets (63 %), 10 replies, 0 errors, no measurement lost.
  ASSUMPTION: the reply of the hub covers the repetitions of `bad` (same time on the radio).
- Offset and next change from the TZ rule (`nodes_time_info()` in `nodes_logic.c`, host test
  with the CET rule: changes 2026-03-29 01:00 UTC and 2026-10-25 01:00 UTC).
- `node scan` shows the replies and the errors.
- Test 2026-12-05 (VERIFIED): 3 replies, 0 errors in the first 100 s. Node 2 gets the time
  (next change 1806195600 = 2027-03-28 01:00 UTC, correct for CET).

### Wear counters of the hub (Thomas, 2026-12-20)

Why: Thomas: "e-paper full refresh zyklen ... um zu sehen wie schnell sich die komponenten
ihrem lebensende naehern". The values go to the metrics, thus Grafana shows the rate.

Spec:

- E-paper: the full and the partial refreshes for the life of the hub. The UI adds the
  counts since the start (`epd_get_stats()`) to the counts in NVS (namespace `ui`, key
  `epd_life`). It saves once per hour. After a reset, up to one hour of counts is lost. The
  count starts at 0 with this firmware: the refreshes before it are not known.
- Metrics (states): `hub.display_full`, `hub.display_partial`.
- Flash: the erases of the NVS pages, from the NVS page headers (read only, no write for the
  count). NVS gives each page that it starts to use the next sequence number (VERIFIED:
  ESP-IDF v6.1.1 `components/nvs_flash/src/nvs_pagemanager.cpp`, `activatePage()`; header:
  state at byte 0, sequence number at byte 4, `nvs_page.hpp`). Erases = highest sequence
  number + 1 - number of pages (the first use of a page after `erase-flash` needs no erase).
  NVS uses its pages in turn, thus erases / pages = erases of one sector (ASSUMPTION: no
  page is used more than the others).
- Metric (state): `hub.nvs_erases`. System page: `NVS erases` with the value for each sector.
- Limits: e-paper about 1 million refreshes (ASSUMPTION: forum and press numbers, no
  datasheet value for the CrowPanel panel found). Flash: 100000 erase cycles for each sector
  (ASSUMPTION: usual value of NOR flash; the datasheet of the flash chip was not read).
- Test 2026-12-20: `hub.nvs_erases` 25 (4 for each of the 6 sectors), `hub.display_full`
  and `hub.display_partial` in `show status`; system page "E-paper life", "NVS erases 25 (4
  per sector)". Hourly save (VERIFIED in the syslog, without the serial port, which resets
  the hub): `2026-12-20T21:29:00.615Z ... ui: event=epd_life_saved full=5 partial=125`, hub
  uptime without a reset in Carbon. The save of one hour before (20:29 UTC) was lost: the
  Mac with the syslog receiver was in sleep (UDP).
- The UI page buffers (5 KB) are in PSRAM: with them in internal RAM, the system page showed
  16 kB internal heap free; in PSRAM, `show status` showed 22999 bytes free.
- Rate (calculation, not measured): the display changes each minute (clock), that is 1440
  refreshes each day, about 525000 each year; 1 of 30 is a full refresh (`UI_FULL_EVERY`).

### Detail pages as tables (Thomas, 2026-12-16)

Why: the detail pages used text columns with spaces. The font (DejaVu Sans) is proportional,
thus the columns were not aligned (VERIFIED: `components/ui/ui.c`, `font_dejavu_18`).

Spec:

- All detail pages (network, time, sensors, nodes, KNX, system) are tables. The overview page
  does not change.
- Each page has 2 table columns (x = 14 and x = 410), each with at most 10 rows.
- The page code and the `detail()` function of a driver write text. One line is one row,
  `\t` separates the cells, `\f` starts the right table column:
  - `name\tnumber\tunit`: a measured value. The number is aligned at the decimal point in
    the table column. The unit comes after the number. The unit cell can have more text, for
    example `ppm (estimate)`.
  - `name\ttext`: a string (MAC, address, counter, state). The text is aligned left.
  - A line without `\t`: text across the full table column (explanations).
- The value cells of a table column start at one x position: the widest name + 12 px.
- A number without a decimal point is aligned as if the point is after its last digit.
- Values from `metrics` get their unit from the key suffix (`components/ui/ui_table.c`):

| Suffix | Unit | Decimals |
|---|---|---|
| `_c` | degree C | 2 |
| `_pct` | % | 1 |
| `_hpa` | hPa | 1 |
| `_ppm` | ppm | 0 |
| `_ppb` | ppb | 0 |
| `_v` | V | 2 |
| `_ohm` | kOhm (value / 1000) | 1 |
| `_lx` | lx | 0 |
| `_s`, `_ms` | s, ms | 0 |
| other | none | 2 |

- The name of a metric is the key without the instance and without the unit suffix; `_` and
  `.` become spaces (`ow1.temperature_c` = `ow1 temperature`).
- Sub-pages (Thomas, 2026-12-20: "blaettern in der node detail seite ... unteren knopf"):
  - The text of a page flows into table columns of 10 rows: left column, right column, then
    the left column of the next sub-page, and so on. `\f` starts the next table column. A
    `\f` at the start of an empty table column does nothing (no empty column).
  - EXIT (the lower key below the rotary switch, GPIO1; Thomas 2026-12-20: "oben ist menu,
    unten ist exit") shows the next sub-page. After the last sub-page, it shows the first
    one. On a page with one sub-page, EXIT does nothing. MENU shows the overview page.
  - The rotary switch (up, down) goes to the next page and shows its first sub-page. The
    refresh each minute keeps the sub-page.
  - The page number shows the sub-page if the page has more than one: `5/9 (2/3)`.
  - At most 4 sub-pages (8 table columns). If the text has more rows, row 10 of the last
    table column shows `...`.
  - Node pages: the metrics first, then `\f` and the state of the radio link. With more than
    20 metrics, the state goes to the next sub-page.
  - Node status (protocol/README.md "Node status"): `uptime_s` is shown as a duration,
    `reset_reason` as text.
  - Host test: `ui_table_columns()` in `components/ui/test/test_ui_table.c`.
  - Test 2026-12-20 (VERIFIED, `screen 1` converted to PNG): page 8/9 "Node bad" shows
    `8/9 (1/2)` with 13 measured values (10 left, 3 right); EXIT gives `8/9 (2/2)` with the
    radio link, uptime, reset cause ("software") and the wear counters. The BME680 and SCD41
    pages have one sub-page: EXIT does not change them, the page number has no `(n/m)`.
- A state metric (counter, accuracy, status, setting) without a unit is a string: no
  decimals, aligned left.
- A cell does not go into the next table column: the display cuts the text at the column
  border.
- Host test: `components/ui/test/test_ui_table.c` (row split, positions, units).
- `screen key up|down|exit|menu` on the console does the same as the key on the board. With
  `screen 1`, an agent can examine each page without the board.
- Test 2026-12-16 (VERIFIED, `screen 1` of all 10 pages, converted to PNG): network, time,
  BME690, SHT4x, SCD41, DS2484, node `balkon` (no packet: RSSI "-"), node `bad` (battery
  63.0 %, 3.89 V, BME280), system. The numbers are aligned at the decimal point, the strings
  start at the same x. One dump had pixels of the overview clock on the network page; the
  next dump did not. ASSUMPTION: `screen` read the frame while the UI task copied it.

### Metrics with the collectd network protocol: none, sign, encrypt (Thomas, 2026-12-16)

Why: the Graphite plaintext protocol has no authentication and no encryption. The collectd
network plugin has the security levels None, Sign and Encrypt. Thomas: "diese
Geschmacksrichtung von encrypted und signed soll unterstuetzt werden", receiver: collectd 5.13.2
with the network plugin and write_graphite to go-carbon.

Protocol (VERIFIED: collectd 5.13.2 `src/network.c`, `src/network.h`, `src/utils/common/common.c`):

| Part | Type | Content |
|---|---|---|
| host | 0x0000 | string with NUL |
| time (high resolution) | 0x0008 | uint64 big endian, seconds x 2^30 |
| plugin | 0x0002 | string with NUL |
| plugin instance | 0x0003 | string with NUL |
| type | 0x0004 | string with NUL |
| type instance | 0x0005 | string with NUL |
| values | 0x0006 | uint16 count (big endian), 1 byte type per value (gauge = 1), 8 bytes per value; gauge = IEEE double, little endian (`htond()` does nothing on a little-endian machine) |
| interval (high resolution) | 0x0009 | uint64 big endian, seconds x 2^30 |
| signature | 0x0200 | length = 36 + user; HMAC-SHA-256 (key = password, data = user + payload), 32 bytes; user; then the payload unchanged |
| encryption | 0x0210 | length = 42 + user + payload; uint16 user length; user; IV 16 random bytes; then AES-256-OFB (key = SHA-256 of the password, IV) over SHA-1 of the payload (20 bytes) + payload |

- Each part: uint16 type, uint16 length (with the 4 header bytes), big endian. Strings: the
  length includes the NUL.
- Transport: UDP, default port 25826. The receiver reads at most 1452 bytes for each packet
  (`network_config_packet_size`, default). Thus the hub sends packets of at most 1452 bytes.
- A receiver with `SecurityLevel Sign` accepts signed and encrypted packets; with `Encrypt`
  only encrypted packets (`network.c`, `parse_packet()`). The user and the password are in its
  `AuthFile` ("user: password").

On the hub:

- New setting `carbon protocol graphite|collectd` (default graphite, as before). collectd:
  UDP, default port 25826.
- `set carbon security none|sign|encrypt <user>` and `set carbon password <text>` (NVS). The
  console never shows the password (`show config`: "set" or "not set").
- Names: host = the hostname of the hub, plugin = the instance (`bme690`, `bad_bme680`, `hub`),
  type = the quantity with the suffix (`temperature_c`, `temperature_c_min`), no instances, value
  type gauge. collectd write_graphite with `Prefix "raumklima."` then makes
  `raumklima.<hostname>.<instance>.<quantity>`, the same path as the plaintext protocol: the
  Grafana dashboard does not change.
- collectd accepts a type only if it is in a types.db file. `tools/receivers/raumklima-types.db`
  has the types of the hub (one data source "value", GAUGE). `collectd types` on the hub console
  prints the lines for all metrics that it has.
- Each batch: packets of at most 1452 bytes; each packet starts with host, time and interval.
- The time is the UTC of the interval boundary, as in the plaintext protocol.
- UDP has no acknowledgment: a batch is sent once. Only a send error (no route, no address)
  keeps it in the buffer.
- Plain C encoder `components/carbon/collectd_proto.c` with crypto functions as arguments, host
  test with libgcrypt (the library of collectd) as crypto. Device: PSA (SHA-1, SHA-256,
  HMAC-SHA-256, AES-256 single blocks for OFB).

Receiver on the Mac: collectd 5.13.2, built from the release tarball with libgcrypt 1.12.5
(Homebrew) into `../collectd` (`./configure --disable-all-plugins --enable-network
--enable-write_graphite --enable-logfile --enable-csv --with-libgcrypt`; with
`--with-libgcrypt=/opt/homebrew` configure does not use libgcrypt and the network plugin has
no Sign/Encrypt). Config `tools/receivers/collectd.conf.in`, start `tools/receivers/start.sh
collectd`: UDP 25826 None, 25827 Sign, 25828 Encrypt, user `hub` with a random password in
`.receivers/collectd/auth` (git-ignored). write_graphite needs `FlushInterval 10`, else a value
waits in its buffer for the next one (VERIFIED: `write_graphite.c`, `wg_flush_nolock()`).

Tests (2026-12-16, VERIFIED):

- Host test `components/carbon/test/test_collectd_proto.c` (in `tools/test_host.sh`): payload
  bytes by hand from the spec; Sign: HMAC of libgcrypt; Encrypt: decrypted with the AES-256-OFB of
  libgcrypt (not with the OFB code of the encoder).
- `tools/collectd_e2e.sh` against collectd 5.13.2: None, Sign and Encrypt arrive in go-carbon; a
  plain packet to the Sign listener, a wrong password and a signed packet to the Encrypt listener
  are refused ("Unsigned packet ... ignored", "Hash mismatch", "Unencrypted packet ... ignored").
- Hub: `event=collectd_crypto_selftest result=ok` (SHA-1, SHA-256, HMAC-SHA-256 RFC 4231,
  AES-256 FIPS-197 through PSA). Encrypt (25828), Sign (25827), None (25826): each 1 batch of 90
  values or more, 0 errors; the values in go-carbon under the same paths as with the plaintext
  protocol (`raumklima.hub-e1a418.bad.illuminance_lx`).

Weak points (from the collectd protocol, not changed here):

- No protection against a replay: the receiver accepts the same packet again.
- Encrypt: SHA-1 of the plaintext inside AES-OFB is not a MAC. A changed ciphertext gives a wrong
  SHA-1 in most cases, but this is weaker than an AEAD such as AES-GCM.
- Sign: the values are readable on the network.

### Next hub tasks

- Roles between hubs, mDNS, receiver for nodes: see `../../docs/plan.md`. Step 4 starts when
  Thomas has the second hub.

### Later, in this structure

- Carbon/syslog over TLS with client certificates (syslog then over TCP, so it buffers while
  the receiver is down).
- OTA over HTTPS, signed images, rollback.
- Board files for XIAO ESP32-S3 / QT Py ESP32-S3 (native USB console instead of UART0).

Done since the first plan: SCD41 with FRC and temperature offset, SHT4x, DS2484 with DS18B20,
BME690 with BSEC3, intervals, Carbon, syslog, crash handling.
