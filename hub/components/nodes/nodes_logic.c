#include "nodes_logic.h"

#include <time.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>

// one position of an object: instance suffix and quantity (protocol/README.md "On the hub")
typedef struct {
    const char *suf;
    const char *q;
    bool state;    // not averaged (BSEC accuracy)
    double unit;   // metric = object value x unit
} pos_t;

static const char *quantity(uint8_t id)
{
    switch (id) {
    case RK_OBJ_TEMPERATURE:
        return "temperature_c";
    case RK_OBJ_HUMIDITY:
        return "humidity_pct";
    case RK_OBJ_PRESSURE:
        return "pressure_hpa";
    case RK_OBJ_BATTERY:
        return "battery_pct";
    case RK_OBJ_VOLTAGE:
        return "voltage_v";
    case RK_OBJ_MOISTURE:
        return "moisture_pct";
    case RK_OBJ_ILLUMINANCE:
        return "illuminance_lx";
    default:
        return NULL;
    }
}

static void add(pos_t *p, int *k, int max, const char *suf, const char *q, bool state, double unit)
{
    if (*k < max) {
        p[*k] = (pos_t){suf, q, state, unit};
        (*k)++;
    }
}

// the positions of an object ID, in the order of protocol/README.md
static int positions(uint16_t layout, uint8_t id, pos_t *p, int max)
{
    static const char *const ow[] = {"_ow1", "_ow2", "_ow3"};
    const char *q = quantity(id);
    int k = 0;
    if (id == RK_OBJ_TEMPERATURE || id == RK_OBJ_HUMIDITY) {
        if (layout & RK_LAYOUT_SHT4X) {
            add(p, &k, max, "", q, false, 1.0);
        }
    }
    if (id == RK_OBJ_TEMPERATURE || id == RK_OBJ_HUMIDITY || id == RK_OBJ_PRESSURE) {
        if (layout & RK_LAYOUT_BME280) {
            add(p, &k, max, "_bme280", q, false, 1.0);
        }
        if (layout & RK_LAYOUT_BME680) {
            add(p, &k, max, "_bme680", q, false, 1.0);
        }
        if (layout & RK_LAYOUT_BME690) {
            add(p, &k, max, "_bme690", q, false, 1.0);
        }
    }
    if (id == RK_OBJ_TEMPERATURE) {
        int n_ow = (layout & RK_LAYOUT_OW_MASK) >> RK_LAYOUT_OW_SHIFT;
        for (int i = 0; i < n_ow; i++) {
            add(p, &k, max, ow[i], q, false, 1.0);
        }
    }
    if ((id == RK_OBJ_BATTERY || id == RK_OBJ_VOLTAGE) && (layout & RK_LAYOUT_BATTERY)) {
        add(p, &k, max, "", q, false, 1.0);
    }
    if (id == RK_OBJ_MOISTURE && (layout & RK_LAYOUT_CHIRP)) {
        add(p, &k, max, "", q, false, 1.0);
    }
    if (id == RK_OBJ_ILLUMINANCE && (layout & RK_LAYOUT_BH1750)) {
        add(p, &k, max, "", q, false, 1.0);
    }
    // BSEC values of the BME690, else of the BME680: the names of the BSEC metrics of the hub
    bool b690 = layout & RK_LAYOUT_BME690;
    if ((layout & RK_LAYOUT_BSEC) && (layout & (RK_LAYOUT_BME680 | RK_LAYOUT_BME690))) {
        const char *bs = b690 ? "_bme690" : "_bme680";
        if (id == RK_OBJ_COUNT8) {
            add(p, &k, max, bs, "iaq_accuracy", true, 1.0);
        } else if (id == RK_OBJ_COUNT16) {
            add(p, &k, max, bs, "iaq", false, 1.0);
            add(p, &k, max, bs, "static_iaq", false, 1.0);
            add(p, &k, max, bs, "co2eq_ppm", false, 1.0);
            if (b690) {
                add(p, &k, max, bs, "tvoc_ppb", false, 1.0);
            } else {
                add(p, &k, max, bs, "bvoc_ppm", false, 0.01);   // sent in 0.01 ppm
            }
        } else if (id == RK_OBJ_COUNT32) {
            add(p, &k, max, bs, "gas_ohm", false, 1.0);
        }
    }
    // node status (bit 11), then wear (bit 12): states of the node itself
    if (layout & RK_LAYOUT_NODE_STATUS) {
        if (id == RK_OBJ_COUNT8) {
            add(p, &k, max, "", "reset_reason", true, 1.0);
        } else if (id == RK_OBJ_COUNT32) {
            add(p, &k, max, "", "uptime_s", true, 1.0);
        }
    }
    if ((layout & RK_LAYOUT_WEAR) && id == RK_OBJ_COUNT32) {
        add(p, &k, max, "", "display_full", true, 1.0);
        add(p, &k, max, "", "display_partial", true, 1.0);
        add(p, &k, max, "", "nvm_writes", true, 1.0);
    }
    return k;
}

int nodes_metrics(const char *name, const rk_obj_t *o, int n, nodes_metric_t *out, int max)
{
    int have_layout = 0, temps = 0;
    uint16_t layout = 0;
    for (int i = 0; i < n; i++) {
        if (o[i].id == RK_OBJ_LAYOUT) {
            layout = (uint16_t)o[i].value;
            have_layout = 1;
        } else if (o[i].id == RK_OBJ_TEMPERATURE) {
            temps++;
        }
    }
    if (!have_layout) {   // first node firmware: SHT4x first, then up to 3 DS18B20
        if (temps < 1 || temps > 4) {
            return -1;
        }
        layout = RK_LAYOUT_SHT4X | (uint16_t)((temps - 1) << RK_LAYOUT_OW_SHIFT);
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (o[i].id == RK_OBJ_LAYOUT) {
            continue;
        }
        pos_t p[8];
        int np = positions(layout, o[i].id, p, 8);
        if (o[i].index >= np) {
            return -1;   // an object that the layout does not have
        }
        if (!o[i].valid) {
            continue;
        }
        if (k >= max) {
            return -1;
        }
        const pos_t *ps = &p[o[i].index];
        int w = snprintf(out[k].key, sizeof(out[k].key), "%s%s.%s", name, ps->suf, ps->q);
        if (w < 0 || (size_t)w >= sizeof(out[k].key)) {
            return -1;
        }
        out[k].value = (float)(o[i].value * ps->unit);
        out[k].state = ps->state;
        k++;
    }
    // each position of the layout must be there (the node sends "no value" for a missing one)
    static const uint8_t ids[] = {RK_OBJ_TEMPERATURE, RK_OBJ_HUMIDITY, RK_OBJ_PRESSURE,
                                  RK_OBJ_COUNT8,      RK_OBJ_COUNT16,  RK_OBJ_COUNT32};
    for (size_t j = 0; j < sizeof(ids); j++) {
        pos_t p[8];
        int want = positions(layout, ids[j], p, 8), got = 0;
        for (int i = 0; i < n; i++) {
            got += o[i].id == ids[j];
        }
        if (got != want) {
            return -1;
        }
    }
    return k;
}

bool nodes_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n >= NODES_NAME_LEN) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!isalnum((unsigned char)name[i]) && name[i] != '_' && name[i] != '-') {
            return false;
        }
    }
    return true;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

bool nodes_addr_parse(const char *s, uint8_t addr[6])
{
    if (strlen(s) != 17) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        int h = hexval(s[3 * i]), l = hexval(s[3 * i + 1]);
        if (h < 0 || l < 0 || (i < 5 && s[3 * i + 2] != ':')) {
            return false;
        }
        addr[i] = (uint8_t)(h << 4 | l);
    }
    return true;
}

void nodes_addr_format(const uint8_t a[6], char *buf, size_t len)
{
    snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

bool nodes_key_parse(const char *hex, uint8_t key[RK_KEY_LEN])
{
    if (strlen(hex) != 2 * RK_KEY_LEN) {
        return false;
    }
    for (int i = 0; i < RK_KEY_LEN; i++) {
        int h = hexval(hex[2 * i]), l = hexval(hex[2 * i + 1]);
        if (h < 0 || l < 0) {
            return false;
        }
        key[i] = (uint8_t)(h << 4 | l);
    }
    return true;
}

uint32_t nodes_missed(bool have_last, uint32_t last, uint32_t counter)
{
    if (!have_last || counter <= last) {
        return 0;
    }
    uint32_t gap = counter - last - 1;
    return gap < NODES_GAP_RESTART ? gap : 0;
}

nodes_level_t nodes_silence(int64_t age_us)
{
    return age_us >= NODES_ALARM_US ? NODES_ALARM : (age_us >= NODES_WARN_US ? NODES_WARN : NODES_OK);
}

// ---------------------------------------------------------------- time reply

// days since 1970-01-01 of a civil date (H. Hinnant, "chrono-Compatible Low-Level Date
// Algorithms", days_from_civil)
static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// local time - UTC in minutes at t (TZ rule of the C library)
static int offset_min(int64_t t)
{
    time_t tt = (time_t)t;
    struct tm l;
    localtime_r(&tt, &l);
    int64_t as_utc = days_from_civil(l.tm_year + 1900, l.tm_mon + 1, l.tm_mday) * 86400 + l.tm_hour * 3600 +
                     l.tm_min * 60 + l.tm_sec;
    return (int)((as_utc - t) / 60);
}

void nodes_time_info(int64_t now, rk_time_t *out)
{
    out->utc = (uint32_t)now;
    out->off_min = (int16_t)offset_min(now);
    out->next_utc = RK_TIME_NONE;
    out->next_off_min = out->off_min;
    for (int64_t lo = now, hi = now + 86400; hi <= now + 400LL * 86400; lo = hi, hi += 86400) {
        if (offset_min(hi) == out->off_min) {
            continue;
        }
        while (hi - lo > 1) {   // the first second with the new offset
            int64_t mid = lo + (hi - lo) / 2;
            if (offset_min(mid) == out->off_min) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        out->next_utc = (uint32_t)hi;
        out->next_off_min = (int16_t)offset_min(hi);
        return;
    }
}

bool nodes_wants_time(const rk_obj_t *o, int n)
{
    for (int i = 0; i < n; i++) {
        if (o[i].id == RK_OBJ_LAYOUT && o[i].valid) {
            return ((uint32_t)o[i].value & RK_LAYOUT_WANT_TIME) != 0;
        }
    }
    return false;
}

int nodes_keys_update(nodes_keys_t *ks, const nodes_metric_t *m, int nm, char (*drop)[48], int max_drop)
{
    // keys of the list that are not in this packet: one more packet without them
    int nd = 0;
    for (int i = 0; i < ks->n;) {
        bool in = false;
        for (int j = 0; j < nm && !in; j++) {
            in = strcmp(ks->k[i].key, m[j].key) == 0;
        }
        if (in) {
            ks->k[i].missing = 0;
        } else if (ks->k[i].missing < NODES_DROP_AFTER) {
            ks->k[i].missing++;
        }
        if (ks->k[i].missing >= NODES_DROP_AFTER && nd < max_drop) {
            strlcpy(drop[nd++], ks->k[i].key, sizeof(drop[0]));
            memmove(&ks->k[i], &ks->k[i + 1], (size_t)(ks->n - i - 1) * sizeof(ks->k[0]));
            ks->n--;
            continue;
        }
        i++;
    }
    // new keys
    for (int j = 0; j < nm; j++) {
        bool known = false;
        for (int i = 0; i < ks->n && !known; i++) {
            known = strcmp(ks->k[i].key, m[j].key) == 0;
        }
        if (!known && ks->n < NODES_KEYS_MAX) {
            strlcpy(ks->k[ks->n].key, m[j].key, sizeof(ks->k[0].key));
            ks->k[ks->n].missing = 0;
            ks->n++;
        }
    }
    return nd;
}
