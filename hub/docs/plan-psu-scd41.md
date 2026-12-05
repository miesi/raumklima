# Plan: separate 3.3 V supply for the SCD41 with an MCP1700-3302

Status: plan, 2026-12-05. Not built. The open questions are at the end.

## Why

- Sensirion recommends a separate low-dropout regulator (LDO) for the SCD4x. The supply
  without the load of the sensor must not change by more than 30 mV, for example because of
  other loads (VERIFIED: SCD4x datasheet v1.5, table 4 note 7, section 2.3).
- On the hub, the SCD41 used the 3.3 V of the CrowPanel together with the ESP32-S3 (Wi-Fi), the
  e-paper and the other sensors. In November 2026 the SCD41 gave 0 ppm and self test 0x0004
  (see `plan.md`, SCD41). The cause is not known: supply or a defective sensor.
- Since the rewiring of 2026-12-05 the SCD41 gives plausible values on the shared 3.3 V (VERIFIED:
  1884 ppm, no 0 ppm values). Thus this plan removes one suspect. It does not prove the cause.

## Data from the datasheets

Sources: Microchip MCP1700 datasheet DS20001826E (2018), Sensirion SCD4x datasheet v1.5
(July 2023). Both read on 2026-12-05.

| Item | Value | Source |
|---|---|---|
| SCD41 peak current at 3.3 V | 175 mA typical, 205 mA maximum, "sustained current" | SCD4x table 4, note 8 |
| SCD41 mean current, periodic mode | 15 mA typical, 18 mA maximum | SCD4x table 4 |
| SCD41 supply | 2.4 V to 5.5 V | SCD4x table 4 |
| MCP1700 output current | 250 mA continuous, current limit 550 mA typical | MCP1700 5.2, 6.5 |
| MCP1700 dropout at 250 mA | 178 mV typical, 350 mV maximum | MCP1700 electrical characteristics |
| MCP1700 input | 2.3 V to 6.0 V | same |
| MCP1700 output tolerance | +-2 % (3.234 V to 3.366 V) | same |
| Output capacitor | minimum 1 uF, ESR 0 to 2 ohm, ceramic, tantalum or aluminum electrolytic | MCP1700 5.2 |
| Input capacitor | 1 uF for loads up to 100 mA, more for higher loads; source impedance less than 10 ohm | MCP1700 3.3, 5.1 |
| TO-92 pins | 1 GND, 2 VIN, 3 VOUT | MCP1700 table 3-1 |
| Thermal resistance | TO-92 92 C/W, SOT-23 212 C/W | MCP1700 temperature specifications |

Results:

- Current: 205 mA is less than 250 mA. The margin is small but sufficient.
- Heat at 5 V input: mean 1.7 V x 18 mA = 31 mW, approximately 3 K in TO-92. During a peak
  0.35 W. No problem.
- The input must be at least approximately 3.65 V (3.3 V + 350 mV). The CrowPanel header has
  only 3V3 and GND. Thus the input must be 5 V: the test pad P2 (VBUS) of the CrowPanel or a
  separate USB supply.
- The TO-92 pin order is not the pin order of a 7805 (IN-GND-OUT). This is the most probable
  error during the assembly.

## Circuit

```
5 V ---+------------+------------- VIN (pin 2)
       |            |              MCP1700-3302
  [100 uF elko] [10 uF ceramic]    VOUT (pin 3) ---+---- short, soldered, < 5 cm ----+--- VDD SCD41 (PIM587)
       |            |                              |                                 |
GND ---+------------+------------- GND  (pin 1) ---+-- [10 uF ceramic]               +-- [1 uF ceramic]
       |                                           |   at pin 3                      |   at the sensor VDD
       +--------- star point GND ------------------+---------------------------------+--- GND SCD41
                                                                                     +--- GND CrowPanel header
```

Parts (from the parts that Thomas has):

| Position | Part | Why |
|---|---|---|
| Input, bulk | 100 uF aluminum electrolytic, 10 V or more, polarity | buffer for the 5 V cable during the 200 mA peaks |
| Input, at pin 2 | 10 uF ceramic | datasheet: more than 1 uF above 100 mA; low ESR |
| Output, at pin 3 | 10 uF ceramic | datasheet minimum 1 uF; margin for the DC bias loss of ceramic capacitors |
| At the sensor VDD | 1 uF ceramic | local decoupling at the end of the line |
| Reserve, output | 100 uF aluminum electrolytic | only if step 5 of the test shows a large drop |

- Tantalum capacitors are not necessary. The datasheet permits ceramic, tantalum and
  aluminum electrolytic capacitors.
- The WIMA film capacitors are not necessary. A 100 nF film capacitor at the sensor does the
  same work as the 1 uF ceramic capacitor, but it is larger and has longer leads.
- ASSUMPTION: the 100 uF reserve capacitor at the output is stable, because its ESR is
  usually less than 2 ohm. The datasheet gives no maximum output capacitance (not found).

## Assembly

- Solder all parts after the MCP1700: the regulator, the two output capacitors and the line to
  the sensor VDD. Put them on a small perfboard at the PIM587.
  - Reason: a plug contact and a jumper wire have approximately 0.1 ohm to 0.2 ohm
    (ASSUMPTION, not measured). At 200 mA this gives 20 mV to 40 mV after the regulator. The
    regulator cannot correct this drop.
- Plugs before the MCP1700 are permitted. The regulator corrects a drop on the 5 V cable. The
  margin is 5.0 V - 3.3 V - 0.35 V = 1.35 V, approximately 6 ohm at 205 mA. ASSUMPTION: a diode
  in the VBUS path of the CrowPanel decreases this margin, but the margin stays sufficient.
- I2C: SDA, SCL and GND can stay on plugs. The peak current does not flow through them.
- The PIM587 pull-up resistors then go to 3.3 V +-2 %. This is in the limit of the ESP32-S3
  GPIOs.
- Do not supply the SCD41 from a source that can be off while the hub operates. If the sensor
  has no supply, the pull-up resistors of bus 1 supply it through SDA and SCL.

## Test

1. Without the sensor: apply 5 V. Measure VIN and VOUT. VOUT must be 3.23 V to 3.37 V. The
   regulator must stay cold. A wrong pin order shows here and not at the sensor.
2. With the sensor, not connected to the ESP32: measure SDA to GND. Expected: approximately
   3.3 V, maximum 3.4 V.
3. Connect to the hub. Restart. `i2c scan`, `scd41 diag`, self test.
4. `scd41 log on` for more than 2 h (the old fault came after approximately 1 h), then 24 h.
   Count the 0 ppm readings and the health checks.
5. Optional, with an oscilloscope or the voltage divider on GPIO9 (`plan.md`, SCD41): VDD at
   the sensor during a peak. Add the 100 uF reserve capacitor only if the drop is large.

## Limits of this plan

- The fault does not occur at this time. Thus a good result with the LDO does not prove that the
  supply was the cause.
- For a battery hub later, the MCP1700-3302 is not correct: below approximately 3.65 V (LiPo)
  the regulator is in dropout and the output goes below 3.3 V. This item belongs in the plan
  for the supply board.

## Open questions (2026-12-05)

1. 5 V source: test pad P2 (VBUS) of the CrowPanel or a separate USB supply? Proposal: P2. The
   panel and the sensor then go on and off together.
2. Package: TO-92 (MCP1700-3302E/TO) or SOT-23? ASSUMPTION for TO-92 (usual convention, not in
   the datasheet): flat side to you, leads down, pin 1 on the left. Test step 1 finds an error.
3. Is it the PIM587? Length of the cable from the header to the sensor?
4. Bus: the SCD41 stays on bus 1 with the BME690, or alone on bus 2 for the test?
5. Oscilloscope available? If not: a console command for the voltage divider on GPIO9.
