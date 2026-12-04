#include "nodes_logic.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

bool nodes_metric_key(const char *name, const rk_obj_t *o, char *buf, size_t len)
{
    const char *q = NULL;
    switch (o->id) {
    case RK_OBJ_TEMPERATURE:
        q = "temperature_c";
        break;
    case RK_OBJ_HUMIDITY:
        q = "humidity_pct";
        break;
    case RK_OBJ_BATTERY:
        q = "battery_pct";
        break;
    case RK_OBJ_VOLTAGE:
        q = "voltage_v";
        break;
    case RK_OBJ_MOISTURE:
        q = "moisture_pct";
        break;
    default:
        return false;
    }
    int n;
    if (o->id == RK_OBJ_TEMPERATURE && o->index > 0) {
        n = snprintf(buf, len, "%s_ow%u.%s", name, o->index, q);   // DS18B20 positions 2 to 4
    } else if (o->index == 0) {
        n = snprintf(buf, len, "%s.%s", name, q);
    } else {
        return false;
    }
    return n > 0 && (size_t)n < len;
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
