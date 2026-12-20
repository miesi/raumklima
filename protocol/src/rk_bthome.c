#include "rk_bthome.h"

#include <math.h>
#include <string.h>

#define HDR 3   // UUID (2) + device information (1)

static void nonce_make(uint8_t nonce[RK_NONCE_LEN], const uint8_t addr[6], uint8_t devinfo, const uint8_t ctr[4])
{
    memcpy(nonce, addr, 6);
    nonce[6] = RK_BTHOME_UUID & 0xFF;
    nonce[7] = RK_BTHOME_UUID >> 8;
    nonce[8] = devinfo;
    memcpy(nonce + 9, ctr, 4);
}

size_t rk_bthome_encrypt(const uint8_t key[RK_KEY_LEN], const uint8_t addr[6], uint32_t counter,
                         const uint8_t *objs, size_t n, uint8_t *svc, size_t svc_len, rk_ccm_fn ccm)
{
    size_t total = HDR + n + 4 + RK_MIC_LEN;
    if (svc_len < total) {
        return 0;
    }
    svc[0] = RK_BTHOME_UUID & 0xFF;
    svc[1] = RK_BTHOME_UUID >> 8;
    svc[2] = RK_BTHOME_DEVINFO_ENC;
    uint8_t *ctr = svc + HDR + n;
    for (int i = 0; i < 4; i++) {
        ctr[i] = (uint8_t)(counter >> (8 * i));
    }
    uint8_t nonce[RK_NONCE_LEN];
    nonce_make(nonce, addr, RK_BTHOME_DEVINFO_ENC, ctr);
    if (ccm(1, key, nonce, objs, n, svc + HDR, ctr + 4) != 0) {
        return 0;
    }
    return total;
}

int rk_bthome_decrypt(const uint8_t key[RK_KEY_LEN], const uint8_t addr[6], const uint8_t *svc, size_t len,
                      uint8_t *objs, size_t *n, uint32_t *counter, rk_ccm_fn ccm)
{
    if (len < HDR + 1 + 4 + RK_MIC_LEN) {
        return len >= HDR && !(svc[2] & 0x01) ? RK_E_FORMAT : RK_E_SHORT;
    }
    if (svc[0] != (RK_BTHOME_UUID & 0xFF) || svc[1] != (RK_BTHOME_UUID >> 8) || svc[2] != RK_BTHOME_DEVINFO_ENC) {
        return RK_E_FORMAT;
    }
    size_t cl = len - HDR - 4 - RK_MIC_LEN;
    if (*n < cl) {
        return RK_E_SPACE;
    }
    const uint8_t *ctr = svc + HDR + cl;
    uint8_t nonce[RK_NONCE_LEN], mic[RK_MIC_LEN];
    nonce_make(nonce, addr, svc[2], ctr);
    memcpy(mic, ctr + 4, RK_MIC_LEN);
    if (ccm(0, key, nonce, svc + HDR, cl, objs, mic) != 0) {
        memset(objs, 0, cl);   // nothing of a packet with a wrong MIC is used
        return RK_E_MIC;
    }
    *n = cl;
    *counter = (uint32_t)ctr[0] | ((uint32_t)ctr[1] << 8) | ((uint32_t)ctr[2] << 16) | ((uint32_t)ctr[3] << 24);
    return 0;
}

typedef struct {
    uint8_t id;
    uint8_t size;    // bytes after the object ID
    bool is_signed;
    double factor;
} objdef_t;

static const objdef_t k_objs[] = {
    {RK_OBJ_BATTERY, 1, false, 1.0},
    {RK_OBJ_TEMPERATURE, 2, true, 0.01},
    {RK_OBJ_HUMIDITY, 2, false, 0.01},
    {RK_OBJ_PRESSURE, 3, false, 0.01},
    {RK_OBJ_ILLUMINANCE, 3, false, 0.01},
    {RK_OBJ_COUNT8, 1, false, 1.0},
    {RK_OBJ_VOLTAGE, 2, false, 0.001},
    {RK_OBJ_MOISTURE, 2, false, 0.01},
    {RK_OBJ_COUNT16, 2, false, 1.0},
    {RK_OBJ_COUNT32, 4, false, 1.0},
    {RK_OBJ_TIMESTAMP, 4, false, 1.0},
    {RK_OBJ_LAYOUT, 2, false, 1.0},
    {RK_OBJ_TZ_NOW, 2, true, 1.0},
    {RK_OBJ_TZ_NEXT, 4, false, 1.0},
    {RK_OBJ_TZ_AFTER, 2, true, 1.0},
};

static const objdef_t *objdef(uint8_t id)
{
    for (size_t i = 0; i < sizeof(k_objs) / sizeof(k_objs[0]); i++) {
        if (k_objs[i].id == id) {
            return &k_objs[i];
        }
    }
    return NULL;
}

// "no value" (our rule): 0xFF (1 byte), 0x7FFF (2 bytes), 0xFFFFFF (3 bytes), 0xFFFFFFFF
// (4 bytes). The layout has none.
static uint32_t novalue(const objdef_t *d)
{
    if (d->id == RK_OBJ_LAYOUT) {
        return 0xFFFFFFFF;
    }
    static const uint32_t m[] = {0, 0xFF, 0x7FFF, 0xFFFFFF, 0xFFFFFFFF};
    return m[d->size];
}

int rk_bthome_parse(const uint8_t *objs, size_t n, rk_obj_t *out, int max)
{
    int k = 0;
    uint8_t last_id = 0, index = 0;
    size_t i = 0;
    while (i < n && k < max) {
        const objdef_t *d = objdef(objs[i]);
        if (!d || objs[i] < last_id) {
            return RK_E_FORMAT;
        }
        if (i + 1 + d->size > n) {
            return RK_E_SHORT;
        }
        index = (k > 0 && objs[i] == last_id) ? (uint8_t)(index + 1) : 0;
        last_id = objs[i];
        uint32_t raw = 0;
        for (int b = 0; b < d->size; b++) {
            raw |= (uint32_t)objs[i + 1 + b] << (8 * b);
        }
        out[k].id = d->id;
        out[k].index = index;
        out[k].valid = raw != novalue(d);
        int64_t v = (d->is_signed && d->size == 2) ? (int16_t)raw : (int64_t)raw;
        out[k].value = out[k].valid ? v * d->factor : 0;
        k++;
        i += 1 + d->size;
    }
    return k;
}

size_t rk_bthome_put(uint8_t *buf, size_t len, uint8_t id, double value, bool valid)
{
    const objdef_t *d = objdef(id);
    if (!d || len < 1u + d->size) {
        return 0;
    }
    uint32_t raw = novalue(d);
    if (valid) {
        double r = round(value / d->factor);
        // the "no value" marker is the top value, thus the maximum is one less; NaN fails too
        double lo = d->is_signed ? -32768 : 0;
        double hi = d->id == RK_OBJ_LAYOUT ? 0xFFFF : (double)novalue(d) - 1;
        if (!(r >= lo && r <= hi)) {
            return 0;
        }
        raw = (uint32_t)(int64_t)r;
    }
    buf[0] = id;
    for (int b = 0; b < d->size; b++) {
        buf[1 + b] = (uint8_t)(raw >> (8 * b));
    }
    return 1u + d->size;
}

bool rk_replay_accept(rk_replay_t *r, uint32_t counter)
{
    if (r->have && counter <= r->last) {
        return false;
    }
    r->have = true;
    r->last = counter;
    return true;
}

// ------------------------------------------------------------------ time reply

static const uint8_t k_time_ids[] = {RK_OBJ_TIMESTAMP, RK_OBJ_TZ_NOW, RK_OBJ_TZ_NEXT, RK_OBJ_TZ_AFTER};

size_t rk_time_reply_make(const uint8_t key[RK_KEY_LEN], const uint8_t hub_addr[6], uint32_t node_counter,
                          const rk_time_t *t, uint8_t *svc, size_t len, rk_ccm_fn ccm)
{
    uint8_t objs[16];
    double v[] = {t->utc, t->off_min, t->next_utc, t->next_off_min};
    bool valid[] = {true, true, t->next_utc != RK_TIME_NONE, true};
    size_t n = 0;
    for (int i = 0; i < 4; i++) {
        size_t w = rk_bthome_put(objs + n, sizeof(objs) - n, k_time_ids[i], v[i], valid[i]);
        if (!w) {
            return 0;
        }
        n += w;
    }
    return rk_bthome_encrypt(key, hub_addr, node_counter, objs, n, svc, len, ccm);
}

int rk_time_reply_check(const uint8_t key[RK_KEY_LEN], const uint8_t hub_addr[6], const uint8_t *svc, size_t len,
                        uint32_t expected, rk_time_t *t, rk_ccm_fn ccm)
{
    uint8_t objs[32];
    size_t n = sizeof(objs);
    uint32_t ctr;
    int r = rk_bthome_decrypt(key, hub_addr, svc, len, objs, &n, &ctr, ccm);
    if (r) {
        return r;
    }
    rk_obj_t o[5];
    int k = rk_bthome_parse(objs, n, o, 5);
    if (k != 4) {
        return k < 0 ? k : RK_E_FORMAT;
    }
    for (int i = 0; i < 4; i++) {
        if (o[i].id != k_time_ids[i] || (i != 2 && !o[i].valid)) {
            return RK_E_FORMAT;
        }
    }
    if (ctr != expected) {
        return RK_E_STALE;
    }
    t->utc = (uint32_t)o[0].value;
    t->off_min = (int16_t)o[1].value;
    t->next_utc = o[2].valid ? (uint32_t)o[2].value : RK_TIME_NONE;
    t->next_off_min = (int16_t)o[3].value;
    return 0;
}

int rk_time_offset_at(const rk_time_t *t, uint32_t utc)
{
    return (t->next_utc != RK_TIME_NONE && utc >= t->next_utc) ? t->next_off_min : t->off_min;
}

const char *rk_reset_cause_text(int code)
{
    static const char *const t[] = {"power-on", "reset pin", "software", "watchdog",
                                    "CPU lockup", "debugger", "wake-up", "other"};
    if (code < 0 || code >= (int)(sizeof(t) / sizeof(t[0]))) {
        return "unknown";
    }
    return t[code];
}
