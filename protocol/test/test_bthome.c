// Host test for rk_bthome.c. Vector 1 is the example of bthome.io/encryption (read
// 2026-12-04). AES-CCM on the host: OpenSSL (test/ccm_openssl.c). Run: protocol/test.sh
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "rk_bthome.h"

int rk_ccm_openssl(int encrypt, const uint8_t key[16], const uint8_t nonce[13], const uint8_t *in, size_t len,
                   uint8_t *out, uint8_t mic[4]);

static int fails;

#define CHECK(cond, ...)                                                                                       \
    do {                                                                                                       \
        if (!(cond)) {                                                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                        \
            printf(__VA_ARGS__);                                                                               \
            printf("\n");                                                                                      \
            fails++;                                                                                           \
        }                                                                                                      \
    } while (0)

static size_t unhex(const char *h, uint8_t *out)
{
    size_t n = 0;
    while (h[0] && h[1]) {
        unsigned v;
        sscanf(h, "%2x", &v);
        out[n++] = (uint8_t)v;
        h += 2;
    }
    return n;
}

static void hex(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02x", b[i]);
    }
    out[2 * n] = '\0';
}

int main(void)
{
    uint8_t key[16], addr[6], objs[32], svc[64], back[32];
    unhex("231d39c1d7cc1ab1aee224cd096db932", key);
    unhex("5448e68f80a5", addr);
    size_t n = unhex("02ca0903bf13", objs);

    // vector 1: encrypt
    size_t sl = rk_bthome_encrypt(key, addr, 1122867, objs, n, svc, sizeof(svc), rk_ccm_openssl);
    char h[140];
    hex(svc, sl, h);
    CHECK(strcmp(h, "d2fc41e445f3c9962b332211006c7c4519") == 0, "encrypt: %s", h);

    // vector 1: decrypt
    size_t bn = sizeof(back);
    uint32_t ctr = 0;
    int r = rk_bthome_decrypt(key, addr, svc, sl, back, &bn, &ctr, rk_ccm_openssl);
    CHECK(r == 0 && bn == n && memcmp(back, objs, n) == 0 && ctr == 1122867, "decrypt: r=%d n=%zu ctr=%u", r, bn,
          (unsigned)ctr);

    // a changed bit: MIC error, no output
    svc[4] ^= 0x01;
    bn = sizeof(back);
    CHECK(rk_bthome_decrypt(key, addr, svc, sl, back, &bn, &ctr, rk_ccm_openssl) == RK_E_MIC, "tampered data");
    svc[4] ^= 0x01;
    // a different address: MIC error
    addr[5] ^= 0x01;
    bn = sizeof(back);
    CHECK(rk_bthome_decrypt(key, addr, svc, sl, back, &bn, &ctr, rk_ccm_openssl) == RK_E_MIC, "other address");
    addr[5] ^= 0x01;
    // not encrypted, wrong UUID, too short
    uint8_t plain[] = {0xd2, 0xfc, 0x40, 0x02, 0xca, 0x09};
    bn = sizeof(back);
    CHECK(rk_bthome_decrypt(key, addr, plain, sizeof(plain), back, &bn, &ctr, rk_ccm_openssl) == RK_E_FORMAT,
          "unencrypted packet must be refused");
    uint8_t other[sizeof(svc)];
    memcpy(other, svc, sl);
    other[0] = 0x1a;
    CHECK(rk_bthome_decrypt(key, addr, other, sl, back, &bn, &ctr, rk_ccm_openssl) == RK_E_FORMAT, "wrong UUID");
    CHECK(rk_bthome_decrypt(key, addr, svc, 11, back, &bn, &ctr, rk_ccm_openssl) == RK_E_SHORT, "too short");

    // parse vector 1 objects
    rk_obj_t o[8];
    int k = rk_bthome_parse(objs, n, o, 8);
    CHECK(k == 2, "parse count %d", k);
    CHECK(o[0].id == RK_OBJ_TEMPERATURE && o[0].index == 0 && o[0].valid && fabs(o[0].value - 25.06) < 1e-9,
          "temperature %f", o[0].value);
    CHECK(o[1].id == RK_OBJ_HUMIDITY && o[1].valid && fabs(o[1].value - 50.55) < 1e-9, "humidity %f", o[1].value);

    // node 1 layout: SHT4x temperature, 2 DS18B20 (the second has no value), humidity
    uint8_t b[32];
    size_t bl = 0;
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_TEMPERATURE, 21.37, true);
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_TEMPERATURE, -5.5, true);
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_TEMPERATURE, 0, false);
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_HUMIDITY, 48.2, true);
    hex(b, bl, h);
    CHECK(strcmp(h, "02590802dafd02ff7f03d412") == 0, "put: %s", h);
    k = rk_bthome_parse(b, bl, o, 8);
    CHECK(k == 4, "parse count %d", k);
    CHECK(o[1].index == 1 && o[1].valid && fabs(o[1].value + 5.5) < 1e-9, "ds18b20 1: %f", o[1].value);
    CHECK(o[2].index == 2 && !o[2].valid, "ds18b20 2 must be invalid");
    CHECK(o[3].id == RK_OBJ_HUMIDITY && o[3].index == 0 && fabs(o[3].value - 48.2) < 1e-9, "humidity %f",
          o[3].value);

    // battery, voltage, moisture; battery 0xff = no value
    bl = 0;
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_BATTERY, 97, true);
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_VOLTAGE, 3.074, true);
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_MOISTURE, 30.74, true);
    hex(b, bl, h);
    CHECK(strcmp(h, "01610c020c14020c") == 0, "put 2: %s", h);   // values of bthome.io/format
    k = rk_bthome_parse(b, bl, o, 8);
    CHECK(k == 3 && o[0].value == 97 && fabs(o[1].value - 3.074) < 1e-9 && fabs(o[2].value - 30.74) < 1e-9,
          "parse 2");

    // pressure (bthome.io/format example 04138A01 = 1008.83 hPa) and the layout object
    bl = 0;
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_PRESSURE, 1008.83, true);
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_PRESSURE, 0, false);
    bl += rk_bthome_put(b + bl, sizeof(b) - bl, RK_OBJ_LAYOUT, 0x0023, true);
    hex(b, bl, h);
    CHECK(strcmp(h, "04138a0104fffffff02300") == 0, "put 3: %s", h);
    k = rk_bthome_parse(b, bl, o, 8);
    CHECK(k == 3 && o[0].id == RK_OBJ_PRESSURE && o[0].valid && fabs(o[0].value - 1008.83) < 1e-9, "pressure");
    CHECK(o[1].index == 1 && !o[1].valid, "second pressure: no value");
    CHECK(o[2].id == RK_OBJ_LAYOUT && o[2].valid && o[2].value == 0x23, "layout");
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_PRESSURE, 167772.15, true) == 0, "pressure on the marker");
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_LAYOUT, 70000, true) == 0, "layout range");

    // out of order and unknown object IDs are refused
    uint8_t bad1[] = {0x03, 0xbf, 0x13, 0x02, 0xca, 0x09};
    CHECK(rk_bthome_parse(bad1, sizeof(bad1), o, 8) == RK_E_FORMAT, "order");
    uint8_t bad2[] = {0x02, 0xca, 0x09, 0x99, 0x00};
    CHECK(rk_bthome_parse(bad2, sizeof(bad2), o, 8) == RK_E_FORMAT, "unknown object");
    uint8_t bad3[] = {0x02, 0xca};
    CHECK(rk_bthome_parse(bad3, sizeof(bad3), o, 8) == RK_E_SHORT, "cut object");
    // a value out of range is not encoded
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_TEMPERATURE, 400.0, true) == 0, "range");
    CHECK(rk_bthome_put(b, 2, RK_OBJ_TEMPERATURE, 20.0, true) == 0, "buffer");
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_HUMIDITY, 327.67, true) == 0, "humidity on the marker");
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_BATTERY, 255, true) == 0, "battery on the marker");

    // replay rule
    rk_replay_t rp = {0};
    CHECK(rk_replay_accept(&rp, 10) == true, "first counter");
    CHECK(rk_replay_accept(&rp, 10) == false, "repetition");
    CHECK(rk_replay_accept(&rp, 9) == false, "older");
    CHECK(rk_replay_accept(&rp, 11) == true, "newer");

    // illuminance: example of bthome.io/format, 05138A14 = 13460.67 lx
    size_t ln = rk_bthome_put(b, sizeof(b), RK_OBJ_ILLUMINANCE, 13460.67, true);
    hex(b, ln, h);
    CHECK(strcmp(h, "05138a14") == 0, "illuminance: %s", h);
    k = rk_bthome_parse(b, ln, o, 8);
    CHECK(k == 1 && o[0].id == RK_OBJ_ILLUMINANCE && o[0].valid && o[0].value > 13460.66 && o[0].value < 13460.68,
          "illuminance parse k=%d", k);
    ln = rk_bthome_put(b, sizeof(b), RK_OBJ_ILLUMINANCE, 0, false);
    hex(b, ln, h);
    CHECK(strcmp(h, "05ffffff") == 0, "illuminance no value: %s", h);
    k = rk_bthome_parse(b, ln, o, 8);
    CHECK(k == 1 && !o[0].valid, "illuminance no value parse");

    // BME680 with BSEC (README "Objects"): accuracy, IAQ, static IAQ, CO2 eq., TVOC eq., gas
    size_t bn2 = 0;
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT8, 3, true);
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT16, 57.4, true);
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT16, 61, true);
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT16, 612, true);
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT16, 345, true);
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT32, 123456, true);
    hex(b, bn2, h);
    CHECK(strcmp(h, "09033d39003d3d003d64023d59013e40e20100") == 0, "bsec objects: %s", h);
    k = rk_bthome_parse(b, bn2, o, 8);
    CHECK(k == 6 && o[0].id == RK_OBJ_COUNT8 && o[0].value == 3 && o[1].index == 0 && o[1].value == 57 &&
              o[2].index == 1 && o[3].index == 2 && o[3].value == 612 && o[4].index == 3 && o[4].value == 345 &&
              o[5].id == RK_OBJ_COUNT32 && o[5].value == 123456,
          "bsec objects parse k=%d", k);
    bn2 = rk_bthome_put(b, sizeof(b), RK_OBJ_COUNT8, 0, false);
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT16, 0, false);
    bn2 += rk_bthome_put(b + bn2, sizeof(b) - bn2, RK_OBJ_COUNT32, 0, false);
    hex(b, bn2, h);
    CHECK(strcmp(h, "09ff3dff7f3effffffff") == 0, "bsec no value: %s", h);
    k = rk_bthome_parse(b, bn2, o, 8);
    CHECK(k == 3 && !o[0].valid && !o[1].valid && !o[2].valid, "bsec no value parse k=%d", k);
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_COUNT16, 32767, true) == 0, "count16 on the marker");
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_COUNT16, 32766, true) == 3, "count16 highest value");
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_COUNT16, -1, true) == 0, "count16 negative");

    // node status and wear (README "Node status", "Wear counters"): codes with text, the
    // largest node packet fits into RK_OBJ_BYTES_MAX
    CHECK(strcmp(rk_reset_cause_text(RK_RESET_POWER_ON), "power-on") == 0, "reset text 0");
    CHECK(strcmp(rk_reset_cause_text(RK_RESET_SOFTWARE), "software") == 0, "reset text 2");
    CHECK(strcmp(rk_reset_cause_text(RK_RESET_OTHER), "other") == 0, "reset text 7");
    CHECK(strcmp(rk_reset_cause_text(8), "unknown") == 0, "reset text 8");
    CHECK(strcmp(rk_reset_cause_text(-1), "unknown") == 0, "reset text -1");
    {
        // SHT4x, BME280, BME690 + BSEC, 3 DS18B20, battery, BH1750, node status, wear
        uint8_t big[RK_OBJ_BYTES_MAX];
        size_t m = 0;
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_BATTERY, 80, true);
        for (int i = 0; i < 6; i++) {
            m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_TEMPERATURE, 21.5, true);
        }
        for (int i = 0; i < 3; i++) {
            m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_HUMIDITY, 45, true);
        }
        for (int i = 0; i < 2; i++) {
            m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_PRESSURE, 980, true);
        }
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_ILLUMINANCE, 30, true);
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT8, 1, true);                // accuracy
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT8, RK_RESET_PIN, true);     // reset cause
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_VOLTAGE, 4.05, true);
        for (int i = 0; i < 4; i++) {
            m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT16, 100, true);
        }
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT32, 55300, true);         // gas
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT32, 7731, true);          // uptime
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT32, 11, true);            // display full
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT32, 321, true);           // display partial
        m += rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_COUNT32, 4294967294.0, true);  // NVM writes
        size_t lm = rk_bthome_put(big + m, sizeof(big) - m, RK_OBJ_LAYOUT,
                                  RK_LAYOUT_SHT4X | RK_LAYOUT_BME280 | RK_LAYOUT_BME690 | RK_LAYOUT_BSEC |
                                      (3 << RK_LAYOUT_OW_SHIFT) | RK_LAYOUT_BATTERY | RK_LAYOUT_BH1750 |
                                      RK_LAYOUT_NODE_STATUS | RK_LAYOUT_WEAR,
                                  true);
        CHECK(lm == 3, "largest packet: layout does not fit, %u bytes before it", (unsigned)m);
        rk_obj_t bo[RK_OBJ_BYTES_MAX / 2];
        k = rk_bthome_parse(big, m + lm, bo, (int)(sizeof(bo) / sizeof(bo[0])));
        // 0 battery, 1-6 temperature, 7-9 humidity, 10-11 pressure, 12 illuminance, 13-14 count8,
        // 15 voltage, 16-19 count16, 20-24 count32, 25 layout
        CHECK(k == 26 && bo[14].id == RK_OBJ_COUNT8 && bo[14].index == 1 && bo[14].value == RK_RESET_PIN &&
                  bo[21].id == RK_OBJ_COUNT32 && bo[21].index == 1 && bo[21].value == 7731 &&
                  bo[24].value == 4294967294.0 && bo[25].id == RK_OBJ_LAYOUT && bo[25].value == 0x1F73,
              "largest packet parse k=%d", k);
    }

    // time reply (README "Time reply"): object bytes, little endian
    size_t tn = 0;
    tn += rk_bthome_put(b + tn, sizeof(b) - tn, RK_OBJ_TIMESTAMP, 1764950400, true);
    tn += rk_bthome_put(b + tn, sizeof(b) - tn, RK_OBJ_TZ_NOW, 60, true);
    tn += rk_bthome_put(b + tn, sizeof(b) - tn, RK_OBJ_TZ_NEXT, 1774746000, true);
    tn += rk_bthome_put(b + tn, sizeof(b) - tn, RK_OBJ_TZ_AFTER, -300, true);
    hex(b, tn, h);
    CHECK(strcmp(h, "5080013369f83c00f99079c869fad4fe") == 0, "time objects: %s", h);
    k = rk_bthome_parse(b, tn, o, 8);
    CHECK(k == 4 && o[0].value == 1764950400.0 && o[1].value == 60 && o[2].value == 1774746000.0 && o[3].value == -300,
          "time objects parse k=%d", k);
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_TIMESTAMP, 4294967295.0, true) == 0, "timestamp on the marker");
    CHECK(rk_bthome_put(b, sizeof(b), RK_OBJ_TIMESTAMP, 0, false) == 5 && b[1] == 0xFF && b[4] == 0xFF,
          "timestamp no value");

    // time reply: make and check
    uint8_t hub[6], rep[64];
    unhex("a0b1c2d3e4f5", hub);
    rk_time_t tt = {.utc = 1764950400, .off_min = 60, .next_utc = 1774746000, .next_off_min = 120}, got;
    size_t rl = rk_time_reply_make(key, hub, 4711, &tt, rep, sizeof(rep), rk_ccm_openssl);
    CHECK(rl == 3 + 16 + 4 + 4, "reply length %zu", rl);
    memset(&got, 0, sizeof(got));
    r = rk_time_reply_check(key, hub, rep, rl, 4711, &got, rk_ccm_openssl);
    CHECK(r == 0 && got.utc == tt.utc && got.off_min == 60 && got.next_utc == tt.next_utc && got.next_off_min == 120,
          "reply check r=%d", r);
    CHECK(rk_time_reply_check(key, hub, rep, rl, 4712, &got, rk_ccm_openssl) == RK_E_STALE, "old reply");
    CHECK(rk_time_reply_check(key, addr, rep, rl, 4711, &got, rk_ccm_openssl) == RK_E_MIC, "other hub address");
    rep[5] ^= 1;
    CHECK(rk_time_reply_check(key, hub, rep, rl, 4711, &got, rk_ccm_openssl) == RK_E_MIC, "changed reply");
    rep[5] ^= 1;
    tt.next_utc = RK_TIME_NONE;
    rl = rk_time_reply_make(key, hub, 4711, &tt, rep, sizeof(rep), rk_ccm_openssl);
    CHECK(rk_time_reply_check(key, hub, rep, rl, 4711, &got, rk_ccm_openssl) == 0 && got.next_utc == RK_TIME_NONE,
          "no next change");
    // a node packet (sensor objects) with the right key and counter is not a time reply
    sl = rk_bthome_encrypt(key, hub, 4711, objs, n, svc, sizeof(svc), rk_ccm_openssl);
    CHECK(rk_time_reply_check(key, hub, svc, sl, 4711, &got, rk_ccm_openssl) == RK_E_FORMAT, "sensor packet");

    // local offset at a time
    tt.next_utc = 1774746000;
    CHECK(rk_time_offset_at(&tt, 1774745999) == 60 && rk_time_offset_at(&tt, 1774746000) == 120, "offset change");
    tt.next_utc = RK_TIME_NONE;
    CHECK(rk_time_offset_at(&tt, 4000000000u) == 60, "offset without change");

    CHECK(rk_selftest(rk_ccm_openssl) == 0, "selftest with OpenSSL");

    printf("%s (%d failures)\n", fails ? "FAILED" : "all tests passed", fails);
    return fails ? 1 : 0;
}
