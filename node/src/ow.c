// DS18B20: commands from the Maxim datasheet (19-7487): CONVERT T 0x44, READ SCRATCHPAD 0xBE,
// WRITE SCRATCHPAD 0x4E. 10 bit resolution: configuration byte 0x3F, 187.5 ms conversion.
#include "ow.h"

#include <stdlib.h>
#include <string.h>
#include <zephyr/drivers/w1.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ow, LOG_LEVEL_INF);

#define FAMILY_DS18B20 0x28
#define CONV_10BIT_MS 188
#define POWER_ON_RAW 0x0550   // 85.0 degrees C: power-on value, not a measurement

struct search_ctx {
    uint64_t rom[8];
    int n;
};

static void found(struct w1_rom rom, void *user)
{
    struct search_ctx *c = user;
    if (rom.family == FAMILY_DS18B20 && c->n < (int)ARRAY_SIZE(c->rom)) {
        c->rom[c->n++] = w1_rom_to_uint64(&rom);
    }
}

static int cmp(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static void cfg_of(uint64_t rom, struct w1_slave_config *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    w1_uint64_to_rom(rom, &cfg->rom);
}

int ow_search(const struct device *w1, ow_state_t *s)
{
    struct search_ctx c = {0};
    w1_lock_bus(w1);
    int r = w1_search_rom(w1, found, &c);
    w1_unlock_bus(w1);
    if (r < 0) {
        LOG_WRN("event=search_failed result=%d", r);
        return r;
    }
    qsort(c.rom, c.n, sizeof(c.rom[0]), cmp);
    s->found_total = c.n;
    s->n = c.n < OW_MAX ? c.n : OW_MAX;
    if (c.n > OW_MAX) {
        LOG_WRN("event=too_many found=%d used=%d", c.n, OW_MAX);
    }
    for (int i = 0; i < s->n; i++) {
        s->rom[i] = c.rom[i];
        s->valid[i] = false;
        struct w1_slave_config cfg;
        cfg_of(s->rom[i], &cfg);
        const uint8_t wr[4] = {0x4E, 0x4B, 0x46, 0x3F};   // TH, TL (default values), 10 bit
        w1_lock_bus(w1);
        if (w1_reset_select(w1, &cfg) >= 0) {
            w1_write_block(w1, wr, sizeof(wr));
        }
        w1_unlock_bus(w1);
    }
    return s->n;
}

int ow_measure(const struct device *w1, ow_state_t *s)
{
    if (s->n == 0) {
        return 0;
    }
    w1_lock_bus(w1);
    int r = w1_reset_bus(w1);
    if (r > 0) {   // presence pulse
        w1_write_byte(w1, 0xCC);   // SKIP ROM: all sensors convert at the same time
        w1_write_byte(w1, 0x44);
    }
    w1_unlock_bus(w1);
    if (r <= 0) {
        LOG_WRN("event=no_presence reset=%d", r);
        for (int i = 0; i < s->n; i++) {
            s->valid[i] = false;
        }
        return -EIO;
    }
    k_msleep(CONV_10BIT_MS + 12);
    for (int i = 0; i < s->n; i++) {
        struct w1_slave_config cfg;
        cfg_of(s->rom[i], &cfg);
        uint8_t b[9];
        s->valid[i] = false;
        w1_lock_bus(w1);
        int rs = w1_reset_select(w1, &cfg), rw = -1, rr = -1;
        if (rs >= 0) {
            rw = w1_write_byte(w1, 0xBE);
        }
        if (rw >= 0) {
            rr = w1_read_block(w1, b, 9);
        }
        if (rr >= 0) {
            int16_t raw = (int16_t)((b[1] << 8) | b[0]);
            bool crc_ok = w1_crc8(b, 8) == b[8];
            if (crc_ok && raw != POWER_ON_RAW) {
                s->temp_c[i] = (int16_t)(raw & ~3) / 16.0f;   // 10 bit: the 2 low bits are undefined
                s->valid[i] = true;
            } else {
                LOG_WRN("event=read_bad ow=%d crc_ok=%d crc_calc=0x%02x data=%02x%02x%02x%02x%02x%02x%02x%02x%02x", i + 1, crc_ok, w1_crc8(b, 8), b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8]);
            }
        } else {
            LOG_WRN("event=read_failed ow=%d reset_select=%d write=%d read=%d", i + 1, rs, rw, rr);
        }
        w1_unlock_bus(w1);
    }
    return 0;
}
