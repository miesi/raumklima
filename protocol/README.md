# Radio protocol v0 (node to hub)

Status: version 0 accepted by Thomas 2026-12-04. Version 0 has the uplink only: a node sends
its sensor values, the hubs receive them. Version 1 adds the time reply of the hub (2026-12-05,
"Time reply"). Name and configuration come later. The system plan is in `../docs/plan.md`.

## Why

The nodes and the hubs must have one exact description of the radio data. The node firmware
(nRF54L15, Zephyr) and the hub firmware (ESP32-S3, ESP-IDF) use the same C code from this
directory. Test vectors make sure that the two sides agree.

## Facts

- BTHome v2 (VERIFIED: bthome.io/format and bthome.io/encryption, read 2026-12-04):
  - Service data with the 16 bit UUID 0xFCD2, little endian in the packet (`D2 FC`).
  - Device information byte: bit 0 = encryption, bit 2 = trigger based, bits 5-7 = version
    (`010` = version 2).
  - Objects in the numerical order of their object ID. More objects of one type are
    permitted. Their order must stay the same in each packet.
  - Encryption: AES-CCM, 16 byte key, 4 byte MIC. Nonce = MAC address (6 bytes) + UUID
    (`D2 FC`) + device information byte + counter (4 bytes, little endian). Service data =
    UUID + device information + ciphertext + counter + MIC.
  - The receiver must make sure that the counter increases. Encryption alone does not stop a
    replay.
- A legacy advertising packet has 31 bytes of data. With BTHome encryption, 18 bytes are
  available for the objects (31 - 4 for the service data header - 1 device information -
  4 counter - 4 MIC). An outdoor node with battery, voltage, SHT4x, 3 x DS18B20 and moisture
  needs 23 bytes. Thus version 0 uses extended advertising. The LE Coded PHY also needs
  extended advertising.

## Packet

- Extended advertising, non-connectable, non-scannable. PHY: LE 1M in version 0. The LE
  Coded PHY comes after the range test.
- One AD structure: service data, UUID 0xFCD2, BTHome v2, encrypted (device information byte
  `0x41`).
- At most 96 bytes of objects in one packet (`RK_OBJ_BYTES_MAX`, buffer size of node and hub;
  2026-12-20: node 2 with BSEC needs 47 bytes, with node status and wear 69 bytes).
- Advertising data of the largest packet: 96 bytes of objects + 3 (UUID, device information)
  + 4 (counter) + 4 (MIC) = 107 bytes of service data, + 2 bytes of AD header = 109 bytes. The
  node needs `CONFIG_BT_CTLR_ADV_DATA_LEN_MAX` of 109 or more (2026-12-20: with the default,
  the SoftDevice Controller accepted at most 62 bytes; a packet with node status and wear
  (82 bytes) gave "adv or scan rsp data too large (82 > max 62)"). 109 bytes fit into one
  AUX_ADV_IND packet (no chain).
- The node address is its BLE random static address. The nonce has the address in the order
  that people read it: `54:48:E6:8F:80:A5` gives `54 48 E6 8F 80 A5`. A BLE stack keeps the
  address in the opposite byte order.

## Objects

The node sends only the objects of the sensors that it has, in this order (numerical order
of the object IDs, as BTHome requires):

| Object | ID | Format | Positions |
|---|---|---|---|
| battery | 0x01 | uint8, % | node with a battery |
| temperature | 0x02 | sint16, 0.01 degrees C | SHT4x, BME280, BME680, BME690, then the DS18B20 |
| humidity | 0x03 | uint16, 0.01 % | SHT4x, BME280, BME680, BME690 |
| pressure | 0x04 | uint24, 0.01 hPa | BME280, BME680, BME690 |
| illuminance | 0x05 | uint24, 0.01 lx | BH1750 |
| count | 0x09 | uint8 | BSEC: IAQ accuracy (0 to 3); node status: reset cause |
| voltage | 0x0C | uint16, 0.001 V | node with a battery |
| moisture | 0x14 | uint16, 0.01 % | Chirp |
| count | 0x3D | uint16 | BSEC: IAQ, static IAQ, CO2 equivalent (ppm), VOC (BME680: breath VOC equivalent, 0.01 ppm; BME690: TVOC equivalent, ppb) |
| count | 0x3E | uint32 | BSEC: gas resistance (ohm); node status: uptime (s); wear: display full refreshes, display partial refreshes, NVM writes |
| layout | 0xF0 | uint16, bit mask | always, as the last object |

- The layout object tells the hub which sensors the node has. Thus the hub knows the sensor
  of each position. Bits: 0 = SHT4x, 1 = BME280, 2 = BME680, 4 and 5 = number of DS18B20
  (0 to 3), 6 = battery and voltage, 7 = Chirp, 8 = BH1750 (2026-12-16), 9 = BSEC values (2026-12-20: of the BME690 if
  bit 10 is set, else of the BME680; only with bit 2 or 10), 10 = BME690 (2026-12-20), 11 = node
  status, 12 = wear counters (both 2026-12-20), 15 = the
  node wants
  a time reply (it has a
  display; version 1, "Time reply"). Bit 15 is a flag, not a sensor. BTHome calls the object ID 0xF0 "device type
  id". We use it for the layout. This is our rule, not a BTHome rule.
- Only the sensors in the layout have positions. Example: layout `0x0023` (SHT4x, BME280, 2
  DS18B20) gives 4 temperatures: SHT4x, BME280, DS18B20 1, DS18B20 2.
- The DS18B20 are in the order of their ROM ID, from low to high.
- A sensor that is in the layout but has no value sends the "no value" marker: `0x7FFF`
  (2 bytes), `0xFFFFFF` (pressure, illuminance), `0xFF` (battery, IAQ accuracy), `0xFFFFFFFF`
  (gas resistance). Thus the positions do not move.
- Illuminance (2026-12-16): VERIFIED with bthome.io/format (2026-12-16): object 0x05,
  uint24, factor 0.01, unit lx. The highest value is 167772.14 lx; 0xFFFFFF is "no value".
- BSEC values (layout bit 9, 2026-12-20, Thomas: "CO2 aequivalent und tvoc mindestens"):
  - The node calculates the values with the Bosch BSEC3 library (IAQ solution, config for the
    chip, 3.3 V, 4 days history). One sensor of a node has BSEC: the BME690 if there is one,
    else the BME680. The objects: count 0x09 = IAQ accuracy; 4 x count 0x3D = IAQ, static IAQ,
    CO2 equivalent in ppm, VOC, in this order; count 0x3E = gas resistance in ohm.
  - VOC: BME680 = breath VOC equivalent in 0.01 ppm. BME690 = TVOC equivalent in ppb, only in
    the BSEC LP mode (3 s); in the ULP mode (300 s) "no value", because BSEC3 has no VOC output
    for the BME690 in ULP (VERIFIED: Integration Guide AN011-3301-00, p. 9-10: breath VOC
    "BME688, BME680"; TVOC "LP", "BME690").
  - BSEC3 has no TVOC equivalent for the BME680: `BSEC_OUTPUT_TVOC_EQUIVALENT` is for the
    BME690 in LP mode only; the BME680 has `BSEC_OUTPUT_BREATH_VOC_EQUIVALENT`, 0 to 1000 ppm
    (VERIFIED: BSEC Integration Guide AN011-3301-00, 2026-06-04, output table p. 9-10; a
    subscription with the TVOC output gave `BSEC_E_CONFIG_FEATUREMISMATCH` (-35) on node 2,
    2026-12-20). 0.01 ppm: the typical indoor values are less than 10 ppm (ASSUMPTION); the
    highest value is 327.66 ppm.
  - Why count objects: BTHome has co2 (0x12, ppm) and tvoc (0x13, ug/m3) (VERIFIED:
    bthome.io/format, 2026-12-20). The BSEC values are estimates from the gas resistance: the
    CO2 equivalent is not a CO2 measurement, and the TVOC equivalent is in ppb, not in ug/m3
    (VERIFIED: `bsec_datatypes.h` of BSEC 3, `BSEC_OUTPUT_TVOC_EQUIVALENT` "TVOC Equivalent in
    ppb"; the breath VOC equivalent is in ppm). A BTHome receiver (for example Home Assistant) would show them as a measured CO2 and
    a TVOC in a wrong unit. A count has no unit. The hub knows the meaning from the layout.
    This is our rule, not a BTHome rule.
  - Values above the highest value of the object are sent as the highest value.
  - Without BSEC in the node firmware (the BSEC binary is not in the repository), the node does
    not set bit 9. Before the first BSEC result, it sends "no value".
- Two or more sensors with the same object ID: the positions are in the order of the layout
  bits, from low to high. Example: count 0x3E with bits 9, 11 and 12 = gas resistance, uptime,
  display full refreshes, display partial refreshes, NVM writes.
- Node status (layout bit 11, 2026-12-20, Thomas: "die node muss ihre uptime uebermitteln"):
  - count 0x3E = time since the start of the node firmware, in s.
  - count 0x09 = cause of the last reset. The codes are our rule (the hub has the text):

    | Code | Cause |
    |---|---|
    | 0 | power-on or brownout (no cause in the reset register) |
    | 1 | reset pin |
    | 2 | software (for example `kernel reboot cold`) |
    | 3 | watchdog |
    | 4 | CPU lockup |
    | 5 | debugger (for example the flash tool) |
    | 6 | wake-up from System OFF |
    | 7 | other |

  - The node reads the reset register once at start and clears it. If the register has more
    than one cause, the node sends the first cause of this list: watchdog, CPU lockup,
    software, debugger, reset pin, wake-up, other.
  - BTHome has no uptime object. The duration object 0x42 (uint24, 0.001 s) stops at about
    4.6 hours (VERIFIED: bthome.io/format, 2026-12-20).
- Wear counters (layout bit 12, 2026-12-20, Thomas: "wie schnell sich die komponenten ihrem
  lebensende naehern"): 3 x count 0x3E, for the life of the node, not since the start:
  - display full refreshes, display partial refreshes: refreshes of the node display.
  - NVM writes: the settings writes of the node firmware (counter, BSEC state, settings). This
    is a count of writes that the firmware asks for. The physical writes of the storage (ZMS)
    are not visible to the firmware.
  - The node saves the counters once per hour (Thomas, 2026-12-20). After a reset, the counts
    of up to one hour are lost: the counters show less than the real wear.
  - Limits (shown on the hub, not sent): RRAM of the nRF54L15: 10000 writes for each 128 bit
    word line (VERIFIED: Nordic DevZone, thread 117729, answer of Nordic staff; ASSUMPTION
    that it is the value of the datasheet). E-paper: about 1 million refreshes (ASSUMPTION:
    forum and press numbers, no datasheet value for our panels found).
- The water level (TMAG5273) comes with the indoor node. Its object ID is not decided.

## Counter and repetition

- The counter is 32 bits. It increases by 1 for each measurement, not for each packet.
- The node sends each measurement 3 times, with 50 ms to 150 ms between two packets (random).
  The 3 packets have the same counter. Reason: on the ESP32-S3, Wi-Fi and Bluetooth use the
  same radio, thus the hub does not receive all the time (ASSUMPTION: measure the loss).
- The node keeps the counter in flash. At each start, it adds 1000 to the last value that it
  saved, and saves at least each 1000 measurements. Thus the counter does not go back after a
  reset.
- The hub accepts a packet only if its counter is more than the last counter of this node.
  It ignores the 2 repetitions. After a hub restart, the hub accepts the first counter that
  it receives.

## Keys and registration (version 0)

- Each node has a 16 byte key. `node add <address> <name>` on the hub makes a random key and
  shows it. The operator writes it to the node on the node console (`key set <32 hex
  characters>`). Step 6 of the plan replaces this with a pairing procedure.
- Each hub that must receive the node needs the key. In version 0, the operator adds the
  node on each hub. Step 6 adds the copy from the primary hub.

## On the hub

- Metrics (names as in `hub/CLAUDE.md`):
  - SHT4x: `<name>.temperature_c`, `<name>.humidity_pct`.
  - BME280 and BME680: `<name>_bme280.temperature_c`, `.humidity_pct`, `.pressure_hpa`, the
    same with `_bme680`.
  - BME690 (bit 10): `<name>_bme690.temperature_c`, `.humidity_pct`, `.pressure_hpa`.
  - BSEC (bit 9): `<name>_bme680.iaq` (or `_bme690`), `.static_iaq`, `.co2eq_ppm`,
    `.bvoc_ppm` (BME680) or `.tvoc_ppb` (BME690), `.gas_ohm` and the state `.iaq_accuracy`
    (the names of the BSEC values of the hub sensors).
  - DS18B20: `<name>_ow1.temperature_c` to `<name>_ow3.temperature_c`.
  - Others: `<name>.battery_pct`, `<name>.voltage_v`, `<name>.moisture_pct`,
    `<name>.illuminance_lx` (BH1750).
  - Node status (bit 11): the states `<name>.uptime_s` and `<name>.reset_reason` (the codes
    of "Node status", not the codes of `hub.reset_reason`).
  - Wear counters (bit 12): the states `<name>.display_full`, `<name>.display_partial`,
    `<name>.nvm_writes`.
  - States: `<name>.rssi_dbm`, `<name>.counter`.
- No packet for 10 minutes: warning. No packet for 30 minutes: alarm (Thomas, 2026-11-30).
- A packet from an address that is not registered: the hub records the address once in
  syslog and shows it in `node scan`.

## Test vectors

- `test/vectors.md` and the host test `test/test_bthome.c`.
- Vector 1 is the example of bthome.io/encryption: key `231d39c1d7cc1ab1aee224cd096db932`,
  address `54:48:E6:8F:80:A5`, counter 1122867, objects `02CA09 03BF13`, service data
  `d2fc41e445f3c9962b332211006c7c4519`.

## Time reply (version 1, downlink)

Status: spec 2026-12-05 (Thomas: "bau uhrzeit transport ueber bthome"). It replaces the
proposal with a connection (connectable packets, GATT). `../docs/plan.md` already has the
timing: after its packets, a node with a display keeps its receiver on; the primary hub replies
in this time.

Why without a connection: the hub stays observer and broadcaster only (no GATT, no
connection state), and the node needs no connectable packets.

- Trigger: the primary hub accepts a new counter of a node (replay check passed) and the
  layout object has bit 15 ("wants time", Thomas 2026-12-05). Then it sends one time reply to
  this node. A node without bit 15 gets no reply: each reply takes radio time from the scan of
  the hub (2026-12-05, replies to all nodes for 2 s: 18 of 36 packets received, before 25
  of 30). A secondary hub does not reply. The hub replies only if its
  clock has a time sync (SNTP).
- Packet: extended advertising, non-connectable, non-scannable, the address of the hub. One
  AD structure: service data 0xFCD2, device information `0x41`, encrypted with the key of the
  node. The counter field is the counter of the node packet that the hub replies to (echo).
  The nonce has the hub address, thus it is not the nonce of the node packet.
- Repetition: the hub sends the same bytes for 1 s, interval 100 ms (approximately 10 packets).
  The node received the reply 57 ms to 196 ms after its first packet (2026-12-05).
  It encrypts one time for each reply, thus a nonce never has two different contents.
- Objects, in this order:

| Object | ID | Format | Content |
|---|---|---|---|
| timestamp | 0x50 | uint32, s | UTC (BTHome object "timestamp") |
| offset now | 0xF8 | sint16, min | local time - UTC at the timestamp (our object) |
| next change | 0xF9 | uint32, s | UTC of the next change of the offset; 0xFFFFFFFF = none in 400 days (our object) |
| offset after | 0xFA | sint16, min | offset after the next change (our object) |

- The node calculates the local time from these values. It does not parse a time zone rule.
  One reply each 6 months is sufficient for the summer time. In practice the node gets a
  reply after each measurement.
- The node accepts a reply only if:
  - the MIC is correct with its own key and the address of the sender,
  - the counter is the counter of its last packet (a recorded old reply has an old counter),
  - all 4 objects are there and no other object.
- Error of the time: the hub takes the timestamp (whole seconds, truncated) when it makes the
  reply, after the first packet of the node that it receives. The node takes the time of the
  reception plus 0.5 s. Thus the error is approximately +-0.5 s (VERIFIED 2026-12-05 against
  the Mac clock: +0.16 s, then -0.04 s to -0.36 s). Sufficient for a display in minutes.
- Node: the node starts its scan before its first packet and scans for at most 1.5 s from
  then. It stops 0.3 s after the first good reply (a second hub can reply in this time). A node
  without a display does not scan. A first test scanned only after the 3 packets: the node
  was 0.4 s to 0.7 s late, because the reply had the time of the first packet.
- More than one hub: if replies from 2 different addresses arrive in one scan, the node shows
  a warning (`../docs/plan.md`: only one primary hub).

## Open points

1. Water level object ID.
2. Configuration downlink (name, key): pairing in step 6.
