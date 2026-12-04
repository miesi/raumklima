#include "nodes_logic.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

// instance suffixes of the positions, in the order of protocol/README.md
static int positions(uint16_t layout, uint8_t id, const char **suf, int max)
{
    static const char *const ow[] = {"_ow1", "_ow2", "_ow3"};
    int k = 0;
    if (id == RK_OBJ_TEMPERATURE || id == RK_OBJ_HUMIDITY) {
        if ((layout & RK_LAYOUT_SHT4X) && k < max) {
            suf[k++] = "";
        }
    }
    if (id == RK_OBJ_TEMPERATURE || id == RK_OBJ_HUMIDITY || id == RK_OBJ_PRESSURE) {
        if ((layout & RK_LAYOUT_BME280) && k < max) {
            suf[k++] = "_bme280";
        }
        if ((layout & RK_LAYOUT_BME680) && k < max) {
            suf[k++] = "_bme680";
        }
    }
    if (id == RK_OBJ_TEMPERATURE) {
        int n_ow = (layout & RK_LAYOUT_OW_MASK) >> RK_LAYOUT_OW_SHIFT;
        for (int i = 0; i < n_ow && k < max; i++) {
            suf[k++] = ow[i];
        }
    }
    if ((id == RK_OBJ_BATTERY || id == RK_OBJ_VOLTAGE) && (layout & RK_LAYOUT_BATTERY) && k < max) {
        suf[k++] = "";
    }
    if (id == RK_OBJ_MOISTURE && (layout & RK_LAYOUT_CHIRP) && k < max) {
        suf[k++] = "";
    }
    return k;
}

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
    default:
        return NULL;
    }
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
        const char *q = quantity(o[i].id);
        const char *suf[8];
        int np = positions(layout, o[i].id, suf, 8);
        if (!q || o[i].index >= np) {
            return -1;   // an object that the layout does not have
        }
        if (!o[i].valid) {
            continue;
        }
        if (k >= max) {
            return -1;
        }
        int w = snprintf(out[k].key, sizeof(out[k].key), "%s%s.%s", name, suf[o[i].index], q);
        if (w < 0 || (size_t)w >= sizeof(out[k].key)) {
            return -1;
        }
        out[k].value = (float)o[i].value;
        k++;
    }
    // each position of the layout must be there (the node sends "no value" for a missing one)
    static const uint8_t ids[] = {RK_OBJ_TEMPERATURE, RK_OBJ_HUMIDITY, RK_OBJ_PRESSURE};
    for (size_t j = 0; j < sizeof(ids); j++) {
        const char *suf[8];
        int want = positions(layout, ids[j], suf, 8), got = 0;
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
