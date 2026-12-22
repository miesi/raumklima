// raumklima node (../protocol/README.md, node/README.md).
// Each interval: air sensors, DS18B20, battery -> BTHome objects -> encrypt -> 3 extended
// advertising packets. With the display on: then scan for the time reply of the hub.
#include <stdlib.h>
#include <string.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/device.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>

#include <psa/crypto.h>

#include "battery.h"
#include "display.h"
#ifdef RK_BSEC
#include "iaq.h"
#endif
#include "nodelogic.h"
#include "nvm.h"
#include "ow.h"
#include "rk_bthome.h"

LOG_MODULE_REGISTER(rk, LOG_LEVEL_INF);

#define REPEATS 3
#define GAP_MIN_MS 50
#define GAP_MAX_MS 150
#define CTR_STEP 1000          // counter: +1000 at start, save each 1000 measurements
#define IVL_MIN 30
#define IVL_MAX 3600
#define CAP_MIN 50             // rk capacity: mAh
#define CAP_MAX 20000
#define LISTEN_MS 1500         // protocol/README.md "Time reply": scan at most 1.5 s
#define LISTEN_MORE_MS 300     // after a good reply: a second hub replies at the same time

// 1-Wire master: DS2484 or DS2482-100 on i2c22 or i2c30, the first ready one (set at start)
static const struct device *const w1_cand[] = {DEVICE_DT_GET(DT_NODELABEL(w1_bus)),
                                               DEVICE_DT_GET(DT_NODELABEL(w1_bus_b))};
static const struct device *w1;

// Air sensors in the order of protocol/README.md: SHT4x, BME280, BME680. A sensor that is in
// the devicetree but not ready at start (or fails its first measurement) is not in the layout.
typedef struct {
    const char *name;
    const struct device *dev;   // set at start: the first ready of cand[]
    const struct device *cand[4];   // i2c22 0x76/0x77, then i2c30
    uint16_t bit;           // RK_LAYOUT_*
    bool has_press;
    bool used;              // in the layout (ready at start)
    bool ok;                // last reading valid
    bool bsec;              // driven by BSEC (src/iaq.c), not by a Zephyr driver
    float t, rh, p_hpa;
} air_t;

#define AIR_DEV(label) COND_CODE_1(DT_NODE_EXISTS(DT_NODELABEL(label)), (DEVICE_DT_GET(DT_NODELABEL(label))), (NULL))

static air_t air[] = {
    {"sht45", NULL, {AIR_DEV(sht45), AIR_DEV(sht45_b)}, RK_LAYOUT_SHT4X, false},
    {"bme280", NULL, {AIR_DEV(bme280_76), AIR_DEV(bme280_77), AIR_DEV(bme280_76b), AIR_DEV(bme280_77b)},
     RK_LAYOUT_BME280, true},
    {"bme680", NULL, {AIR_DEV(bme680_76), AIR_DEV(bme680_77), AIR_DEV(bme680_76b), AIR_DEV(bme680_77b)},
     RK_LAYOUT_BME680, true},
    // BME690: only with BSEC (src/iaq.c), Zephyr has no driver for it
    {"bme690", NULL, {NULL}, RK_LAYOUT_BME690, true},
};
#define N_AIR ARRAY_SIZE(air)
#define AIR_BME680 2   // indexes in air[]
#define AIR_BME690 3
static __maybe_unused int bsec_i = -1;   // index in air[] of the sensor with BSEC

// BH1750 (XIAO Logger HAT): i2c22, then i2c30; the first ready one at start
static const struct device *const lux_cand[] = {AIR_DEV(bh1750), AIR_DEV(bh1750_b)};
static const struct device *lux_dev;
static bool lux_ok;
static float lux;

// PCF8563 real-time clock (README "Real-time clock"): keeps UTC
static const struct device *const rtc_dev = AIR_DEV(pcf8563);
static bool rtc_on;                    // ready at start
static bool rtc_written;
static int64_t rtc_written_s;          // uptime of the last write
static uint32_t rtc_reads, rtc_writes, rtc_errors;
static rk_time_t saved_tz;             // "rk/tz": offsets of the last time reply
static bool have_tz;

static struct {
    uint8_t key[RK_KEY_LEN];
    bool have_key;
    uint32_t counter;
    uint32_t saved_counter;
    uint32_t interval_s;
    uint8_t display;   // settings "rk/disp", "rk/bat", "rk/sec" (0 or 1)
    uint8_t battery;
    uint8_t seconds;
    uint16_t capacity_mah;   // "rk/cap": capacity of the cell (printed on it)
    uint8_t iaq_lp;          // "rk/iaqm": BSEC sample period 0 = ULP 300 s, 1 = LP 3 s
} cfg = {.interval_s = 60};

// node status and wear counters (README "Node status and wear counters")
static uint8_t reset_code;             // RK_RESET_*, read once at start
static struct {
    uint32_t full, partial, nvm;       // "rk/wear": counts before this start
} wear;
static int64_t wear_saved_ms;

static K_SEM_DEFINE(kick, 0, 1);       // measure now (shell "rk send", new interval)
static K_SEM_DEFINE(adv_sent, 0, 1);
static struct bt_le_ext_adv *adv;
static uint8_t own_addr[6];            // identity address, most significant byte first
static ow_state_t ow;
static int ow_used;                    // DS18B20 in the layout: found at start, at most OW_MAX
static uint32_t measurements;
static int batt_mv = -1;               // -1: no battery or no reading
static disp_data_t disp = {.batt_pct = -1};
static bool disp_on;                   // display started

// time reply: the scan callback copies the packet, the main thread checks it
typedef struct {
    int64_t rx_ms;     // uptime at reception: the hub made the timestamp just before it
    uint8_t addr[6];   // most significant byte first
    uint8_t len;
    uint8_t svc[40];
} reply_msg_t;
K_MSGQ_DEFINE(reply_q, sizeof(reply_msg_t), 4, 4);
static uint32_t replies_ok, replies_bad;
// bus of a device: the devicetree names are the same on both buses
static const char *bus_of(const struct device *d)
{
    return d == w1_cand[1] ? "i2c30" : "i2c22";
}

static const char *air_bus(const air_t *a)
{
    // cand[0..1] (sht45: cand[0]) are on i2c22, the others on i2c30
    size_t first_b = a->has_press ? 2 : 1;
    for (size_t c = first_b; c < ARRAY_SIZE(a->cand); c++) {
        if (a->dev && a->dev == a->cand[c]) {
            return "i2c30";
        }
    }
    return "i2c22";
}

// ------------------------------------------------------------------ settings ("rk/...")

static int set_cb(const char *name, size_t len, settings_read_cb read_cb, void *arg)
{
    if (!strcmp(name, "key") && len == RK_KEY_LEN) {
        cfg.have_key = read_cb(arg, cfg.key, RK_KEY_LEN) == RK_KEY_LEN;
    } else if (!strcmp(name, "ctr") && len == sizeof(uint32_t)) {
        read_cb(arg, &cfg.saved_counter, sizeof(uint32_t));
    } else if (!strcmp(name, "ivl") && len == sizeof(uint32_t)) {
        read_cb(arg, &cfg.interval_s, sizeof(uint32_t));
    } else if (!strcmp(name, "disp") && len == 1) {
        read_cb(arg, &cfg.display, 1);
    } else if (!strcmp(name, "bat") && len == 1) {
        read_cb(arg, &cfg.battery, 1);
    } else if (!strcmp(name, "sec") && len == 1) {
        read_cb(arg, &cfg.seconds, 1);
    } else if (!strcmp(name, "cap") && len == sizeof(uint16_t)) {
        read_cb(arg, &cfg.capacity_mah, sizeof(uint16_t));
    } else if (!strcmp(name, "iaqm") && len == 1) {
        read_cb(arg, &cfg.iaq_lp, 1);
    } else if (!strcmp(name, "wear") && len == sizeof(wear)) {
        read_cb(arg, &wear, sizeof(wear));
    } else if (!strcmp(name, "tz") && len == sizeof(rk_time_t)) {
        have_tz = read_cb(arg, &saved_tz, sizeof(rk_time_t)) == sizeof(rk_time_t);
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(rk, "rk", NULL, set_cb, NULL, NULL);

static void save_counter(uint32_t v)
{
    cfg.saved_counter = v;
    int r = nvm_save("rk/ctr", &v, sizeof(v));
    if (r) {
        LOG_ERR("event=save_failed what=counter result=%d", r);
    }
}

// ------------------------------------------------------------------ wear counters

// counts for the life of the node: saved counts + counts since the start
static void wear_now(uint32_t *full, uint32_t *partial, uint32_t *nvm)
{
    uint32_t f = 0, p = 0;
    int64_t fm, pm;
    if (disp_on) {
        display_stats(&f, &p, &fm, &pm);
    }
    *full = wear.full + f;
    *partial = wear.partial + p;
    *nvm = wear.nvm + nvm_writes_since_start();
}

static void wear_save(void)
{
    uint32_t v[3];
    wear_now(&v[0], &v[1], &v[2]);
    v[2]++;   // this save is an NVM write too
    int r = nvm_save("rk/wear", v, sizeof(v));
    if (r) {
        LOG_ERR("event=save_failed what=wear result=%d", r);
    }
    wear_saved_ms = k_uptime_get();
    LOG_INF("event=wear_saved display_full=%u display_partial=%u nvm_writes=%u", v[0], v[1], v[2]);
}

// ------------------------------------------------------------------ measurement

#ifdef RK_BSEC
static iaq_values_t iv;   // last BSEC values (read_air)
static bool iv_ok;
#endif

static void read_air(air_t *a)
{
#ifdef RK_BSEC
    if (a->bsec) {
        iaq_get(&iv);
        iv_ok = nl_bsec_fresh(iv.at_ms, k_uptime_get(), iaq_period_s());
        a->ok = iv_ok;
        a->t = iv.t;
        a->rh = iv.rh;
        a->p_hpa = iv.p_hpa;
        return;
    }
#endif
    struct sensor_value t, h, p;
    a->ok = a->used && sensor_sample_fetch(a->dev) == 0 &&
            sensor_channel_get(a->dev, SENSOR_CHAN_AMBIENT_TEMP, &t) == 0 &&
            sensor_channel_get(a->dev, SENSOR_CHAN_HUMIDITY, &h) == 0 &&
            (!a->has_press || sensor_channel_get(a->dev, SENSOR_CHAN_PRESS, &p) == 0);
    if (a->ok) {
        a->t = sensor_value_to_float(&t);
        a->rh = sensor_value_to_float(&h);
        if (a->has_press) {
            a->p_hpa = sensor_value_to_float(&p) * 10.0f;   // Zephyr: kPa
        }
        // a wrong chip at the address gives wrong values (2026-12-20: a BME690 read by the
        // Zephyr BME680 driver gave 3554 hPa)
        a->ok = nl_air_plausible(a->t, a->rh, a->has_press, a->p_hpa);
    }
}

static void read_lux(void)
{
    struct sensor_value v;
    lux_ok = lux_dev && sensor_sample_fetch(lux_dev) == 0 && sensor_channel_get(lux_dev, SENSOR_CHAN_LIGHT, &v) == 0;
    if (lux_ok) {
        lux = sensor_value_to_float(&v);
    }
}

static void measure(void)
{
    for (size_t i = 0; i < N_AIR; i++) {
        read_air(&air[i]);
    }
    read_lux();
    if (w1) {
        ow_measure(w1, &ow);   // the sensors found at start: fixed positions
    }
    if (cfg.battery) {
        int mv = battery_read_mv();
        batt_mv = mv > 0 ? mv : -1;
    }
    measurements++;
}

static uint16_t layout(void)
{
    uint16_t l = (uint16_t)(ow_used << RK_LAYOUT_OW_SHIFT) | RK_LAYOUT_NODE_STATUS | RK_LAYOUT_WEAR;
    if (cfg.battery) {
        l |= RK_LAYOUT_BATTERY;
    }
    if (disp_on) {
        l |= RK_LAYOUT_WANT_TIME;   // the hub replies with the time only to this flag
    }
    if (lux_dev) {
        l |= RK_LAYOUT_BH1750;
    }
    for (size_t i = 0; i < N_AIR; i++) {
        if (air[i].used) {
            l |= air[i].bit;
        }
        if (air[i].bsec) {
            l |= RK_LAYOUT_BSEC;
        }
    }
    return l;
}

// objects in the order of protocol/README.md: temperatures (air sensors, then DS18B20),
// humidity, pressure, layout. A position without a value gets the "no value" marker.
static size_t make_objects(uint8_t *b, size_t len)
{
    size_t n = 0;
    if (cfg.battery) {
        n += rk_bthome_put(b + n, len - n, RK_OBJ_BATTERY, nl_batt_pct(batt_mv), batt_mv > 0);
    }
    for (size_t i = 0; i < N_AIR; i++) {
        if (air[i].used) {
            n += rk_bthome_put(b + n, len - n, RK_OBJ_TEMPERATURE, air[i].t, air[i].ok);
        }
    }
    for (int i = 0; i < ow_used; i++) {
        bool v = i < ow.n && ow.valid[i];
        n += rk_bthome_put(b + n, len - n, RK_OBJ_TEMPERATURE, v ? ow.temp_c[i] : 0, v);
    }
    for (size_t i = 0; i < N_AIR; i++) {
        if (air[i].used) {
            n += rk_bthome_put(b + n, len - n, RK_OBJ_HUMIDITY, air[i].rh, air[i].ok);
        }
    }
    for (size_t i = 0; i < N_AIR; i++) {
        if (air[i].used && air[i].has_press) {
            n += rk_bthome_put(b + n, len - n, RK_OBJ_PRESSURE, air[i].p_hpa, air[i].ok);
        }
    }
    if (lux_dev) {
        n += rk_bthome_put(b + n, len - n, RK_OBJ_ILLUMINANCE, lux, lux_ok);
    }
#ifdef RK_BSEC
    bool bsec = bsec_i >= 0;   // protocol/README.md "BSEC values": count objects
    if (bsec) {
        n += rk_bthome_put(b + n, len - n, RK_OBJ_COUNT8, iv.accuracy, iv_ok);
    }
#endif
    n += rk_bthome_put(b + n, len - n, RK_OBJ_COUNT8, reset_code, true);   // node status
    if (cfg.battery) {
        n += rk_bthome_put(b + n, len - n, RK_OBJ_VOLTAGE, batt_mv / 1000.0, batt_mv > 0);
    }
#ifdef RK_BSEC
    if (bsec) {
        // VOC: BME680 breath VOC in 0.01 ppm, BME690 TVOC in ppb (none in ULP)
        float voc = iaq_chip() == IAQ_BME690 ? iv.voc : iv.voc * 100.0f;
        const float c16[] = {iv.iaq, iv.static_iaq, iv.co2eq_ppm, voc};
        for (size_t i = 0; i < ARRAY_SIZE(c16); i++) {
            bool ok = iv_ok && (i < 3 || iv.has_voc);
            n += rk_bthome_put(b + n, len - n, RK_OBJ_COUNT16, nl_count_clamp(c16[i], NL_COUNT16_MAX), ok);
        }
        n += rk_bthome_put(b + n, len - n, RK_OBJ_COUNT32, nl_count_clamp(iv.gas_ohm, NL_COUNT32_MAX), iv_ok);
    }
#endif
    // node status: uptime; wear: display full, display partial, NVM writes
    uint32_t wf, wp, wn;
    wear_now(&wf, &wp, &wn);
    const double c32[] = {(double)(k_uptime_get() / 1000), wf, wp, wn};
    for (size_t i = 0; i < ARRAY_SIZE(c32); i++) {
        n += rk_bthome_put(b + n, len - n, RK_OBJ_COUNT32, nl_count_clamp(c32[i], NL_COUNT32_MAX), true);
    }
    n += rk_bthome_put(b + n, len - n, RK_OBJ_LAYOUT, layout(), true);
    return n;
}

// ------------------------------------------------------------------ real-time clock

// write the time of the hub into the PCF8563 (first reply after the start, then once per hour)
static void rtc_write(void)
{
    int64_t now_ms = k_uptime_get();
    if (!rtc_on || !nl_rtc_write_due(rtc_written, rtc_written_s, now_ms / 1000)) {
        return;
    }
    struct tm tm;
    nl_utc_to_tm(nl_utc_now(disp.utc_at_sync, disp.uptime_at_sync_ms, now_ms), &tm);
    struct rtc_time rt = {.tm_sec = tm.tm_sec, .tm_min = tm.tm_min, .tm_hour = tm.tm_hour, .tm_mday = tm.tm_mday,
                          .tm_mon = tm.tm_mon, .tm_year = tm.tm_year, .tm_wday = tm.tm_wday, .tm_yday = -1,
                          .tm_isdst = -1};
    int r = rtc_set_time(rtc_dev, &rt);
    if (r) {
        rtc_errors++;
        LOG_ERR("event=rtc_write_failed result=%d", r);
        return;
    }
    rtc_written = true;
    rtc_written_s = now_ms / 1000;
    rtc_writes++;
    LOG_INF("event=rtc_written");
}

// no time, or the last time is 3600 s old: take the time of the PCF8563
static void rtc_read(void)
{
    int64_t now_ms = k_uptime_get();
    if (!rtc_on || !nl_rtc_read_due(disp.src, disp.uptime_at_sync_ms / 1000, now_ms / 1000)) {
        return;
    }
    struct rtc_time rt;
    int r = rtc_get_time(rtc_dev, &rt);
    if (r) {
        rtc_errors++;
        // -ENODATA: the clock lost its supply and has no valid time (driver: VL flag)
        LOG_WRN("event=rtc_read_failed result=%d", r);
        return;
    }
    struct tm tm = {.tm_sec = rt.tm_sec, .tm_min = rt.tm_min, .tm_hour = rt.tm_hour, .tm_mday = rt.tm_mday,
                    .tm_mon = rt.tm_mon, .tm_year = rt.tm_year};
    int64_t utc = nl_utc_from_tm(&tm);
    rtc_reads++;
    if (!nl_utc_valid(utc)) {
        LOG_WRN("event=rtc_not_plausible utc=%lld", utc);
        return;
    }
    disp.src = NL_SRC_RTC;
    disp.utc_at_sync = (uint32_t)utc;
    disp.uptime_at_sync_ms = now_ms;
    if (have_tz) {
        disp.tz = saved_tz;
    } else {
        disp.tz = (rk_time_t){.utc = (uint32_t)utc, .off_min = 0, .next_utc = RK_TIME_NONE, .next_off_min = 0};
    }
    LOG_INF("event=rtc_time utc=%lld tz=%s", utc, have_tz ? "saved" : "none (UTC)");
}

// save the offsets of a time reply when they change (flash: not each minute)
static void save_tz(const rk_time_t *t)
{
    if (have_tz && saved_tz.off_min == t->off_min && saved_tz.next_utc == t->next_utc &&
        saved_tz.next_off_min == t->next_off_min) {
        return;
    }
    saved_tz = *t;
    have_tz = true;
    int r = nvm_save("rk/tz", &saved_tz, sizeof(saved_tz));
    if (r) {
        LOG_ERR("event=save_failed what=tz result=%d", r);
    }
}

// ------------------------------------------------------------------ radio

static void sent_cb(struct bt_le_ext_adv *a, struct bt_le_ext_adv_sent_info *info)
{
    k_sem_give(&adv_sent);
}

static const struct bt_le_ext_adv_cb adv_cb = {.sent = sent_cb};

static int radio_init(void)
{
    int r = bt_enable(NULL);
    if (r) {
        LOG_ERR("event=bt_enable_failed result=%d", r);
        return r;
    }
    bt_addr_le_t ids[1];
    size_t cnt = 1;
    bt_id_get(ids, &cnt);
    for (int i = 0; i < 6; i++) {
        own_addr[i] = ids[0].a.val[5 - i];   // Zephyr keeps the address least significant byte first
    }
    r = bt_le_ext_adv_create(BT_LE_EXT_ADV_NCONN_IDENTITY, &adv_cb, &adv);
    if (r) {
        LOG_ERR("event=adv_create_failed result=%d", r);
    }
    return r;
}

// scan callback (Bluetooth RX thread): copy BTHome service data, check it in the main thread
static bool svc_cb(struct bt_data *d, void *user)
{
    reply_msg_t *m = user;
    if (d->type == BT_DATA_SVC_DATA16 && d->data_len >= 3 && d->data_len <= sizeof(m->svc) && d->data[0] == 0xD2 &&
        d->data[1] == 0xFC) {
        memcpy(m->svc, d->data, d->data_len);
        m->len = d->data_len;
        return false;
    }
    return true;
}

static void scan_recv(const struct bt_le_scan_recv_info *info, struct net_buf_simple *buf)
{
    reply_msg_t m = {.rx_ms = k_uptime_get()};
    bt_data_parse(buf, svc_cb, &m);
    if (m.len) {
        for (int i = 0; i < 6; i++) {
            m.addr[i] = info->addr->a.val[5 - i];
        }
        if (memcmp(m.addr, own_addr, 6) != 0) {
            k_msgq_put(&reply_q, &m, K_NO_WAIT);
        }
    }
}

static struct bt_le_scan_cb scan_cb = {.recv = scan_recv};

// protocol/README.md "Time reply": the scan starts before the first packet, because the hub
// replies to the first packet that it receives and takes the timestamp then. Started
// later, the node takes an old timestamp as "now" (2026-12-05: 0.4 s to 0.7 s late).
static bool listen_start(void)
{
    struct bt_le_scan_param sp = {
        .type = BT_LE_SCAN_TYPE_PASSIVE,
        .options = BT_LE_SCAN_OPT_NONE,
        .interval = 0x0060,   // 60 ms
        .window = 0x0060,     // 100 %
    };
    k_msgq_purge(&reply_q);
    int r = bt_le_scan_start(&sp, NULL);
    if (r) {
        LOG_ERR("event=scan_failed result=%d", r);
    }
    return r == 0;
}

// accept only a reply to counter; at most LISTEN_MS after start
static void listen_for_time(uint32_t counter, int64_t start)
{
    int64_t end = start + LISTEN_MS;
    uint8_t first[6];
    int hubs = 0;
    reply_msg_t m;
    while (k_msgq_get(&reply_q, &m, K_MSEC(MAX(end - k_uptime_get(), 0))) == 0) {
        rk_time_t t;
        int c = rk_time_reply_check(cfg.key, m.addr, m.svc, m.len, counter, &t, rk_ccm_psa);
        if (c == RK_E_MIC) {
            continue;   // packet of another node, or another key
        }
        if (c) {
            replies_bad++;
            LOG_WRN("event=reply_refused result=%d", c);
            continue;
        }
        if (hubs == 0) {
            int64_t now = k_uptime_get();
            disp.src = NL_SRC_HUB;
            disp.utc_at_sync = t.utc;
            disp.uptime_at_sync_ms = m.rx_ms;
            disp.tz = t;
            save_tz(&t);
            rtc_write();
            memcpy(first, m.addr, 6);
            hubs = 1;
            replies_ok++;
            LOG_INF("event=time utc=%u offset_min=%d next=%u after_min=%d ms=%lld", t.utc, t.off_min, t.next_utc,
                    t.next_off_min, m.rx_ms - start);
            end = MIN(end, now + LISTEN_MORE_MS);
        } else if (memcmp(first, m.addr, 6) != 0) {
            hubs = 2;
            LOG_WRN("event=two_hubs_reply");
        }
    }
    bt_le_scan_stop();
    disp.two_hubs = hubs == 2;
}

static void send_measurement(void)
{
    if (!cfg.have_key) {
        LOG_WRN("event=no_key hint=\"rk key <32 hex characters> from 'node add' on the hub\"");
        return;
    }
    uint8_t objs[RK_OBJ_BYTES_MAX], svc[RK_OBJ_BYTES_MAX + 16];   // svc: UUID, info, counter, MIC
    size_t on = make_objects(objs, sizeof(objs));
    cfg.counter++;
    if (cfg.counter >= cfg.saved_counter + CTR_STEP) {
        save_counter(cfg.counter);
    }
    size_t sl = rk_bthome_encrypt(cfg.key, own_addr, cfg.counter, objs, on, svc, sizeof(svc), rk_ccm_psa);
    if (!sl) {
        LOG_ERR("event=encrypt_failed");
        return;
    }
    struct bt_data ad = {.type = BT_DATA_SVC_DATA16, .data_len = (uint8_t)sl, .data = svc};
    int r = bt_le_ext_adv_set_data(adv, &ad, 1, NULL, 0);
    int64_t start = k_uptime_get();
    bool listening = disp_on && r == 0 && listen_start();
    for (int i = 0; r == 0 && i < REPEATS; i++) {
        if (i) {
            k_msleep(GAP_MIN_MS + sys_rand32_get() % (GAP_MAX_MS - GAP_MIN_MS + 1));
        }
        k_sem_reset(&adv_sent);
        r = bt_le_ext_adv_start(adv, BT_LE_EXT_ADV_START_PARAM(0, 1));   // one advertising event
        if (r == 0 && k_sem_take(&adv_sent, K_MSEC(500)) != 0) {
            LOG_WRN("event=adv_no_sent_callback");
            bt_le_ext_adv_stop(adv);
        }
    }
    if (r) {
        LOG_ERR("event=adv_failed result=%d", r);
    }
    if (listening) {
        listen_for_time(cfg.counter, start);
    }
}

// one air sensor for the display: SHT4x, else BME280, else BME680
static void update_display(void)
{
    if (!disp_on) {
        return;
    }
    disp.air_ok = false;
    disp.p_ok = false;
    for (size_t i = 0; i < N_AIR; i++) {
        if (air[i].used && air[i].ok && !disp.air_ok) {
            disp.air_ok = true;
            disp.t = air[i].t;
            disp.rh = air[i].rh;
        }
        if (air[i].used && air[i].ok && air[i].has_press && !disp.p_ok) {
            disp.p_ok = true;
            disp.p_hpa = air[i].p_hpa;
        }
    }
#ifdef RK_BSEC
    disp.iaq_ok = iv_ok;
    disp.iaq = iv.iaq;
    disp.iaq_acc = iv.accuracy;
#endif
    disp.n_ow = MIN(ow_used, DISP_OW_MAX);
    for (int i = 0; i < disp.n_ow; i++) {
        disp.ow_ok[i] = i < ow.n && ow.valid[i];
        disp.ow_t[i] = ow.temp_c[i];
    }
    disp.lux_ok = lux_dev && lux_ok;
    disp.lux = lux;
    disp.batt_pct = cfg.battery && batt_mv > 0 ? nl_batt_pct(batt_mv) : -1;
    display_update(&disp);
}

// ------------------------------------------------------------------ shell

static int hexnib(char c)
{
    return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                                            : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
}

static int cmd_key(const struct shell *sh, size_t argc, char **argv)
{
    uint8_t k[RK_KEY_LEN];
    if (strlen(argv[1]) != 2 * RK_KEY_LEN) {
        shell_error(sh, "32 hex characters");
        return -EINVAL;
    }
    for (int i = 0; i < RK_KEY_LEN; i++) {
        int h = hexnib(argv[1][2 * i]), l = hexnib(argv[1][2 * i + 1]);
        if (h < 0 || l < 0) {
            shell_error(sh, "32 hex characters");
            return -EINVAL;
        }
        k[i] = (uint8_t)(h << 4 | l);
    }
    int r = nvm_save("rk/key", k, sizeof(k));
    if (r) {
        shell_error(sh, "save failed: %d", r);
        return r;
    }
    memcpy(cfg.key, k, sizeof(k));
    cfg.have_key = true;
    shell_print(sh, "key saved");
    k_sem_give(&kick);
    return 0;
}

static int cmd_interval(const struct shell *sh, size_t argc, char **argv)
{
    uint32_t v = strtoul(argv[1], NULL, 10);
    if (v < IVL_MIN || v > IVL_MAX) {
        shell_error(sh, "%d..%d s", IVL_MIN, IVL_MAX);
        return -EINVAL;
    }
    cfg.interval_s = v;
    nvm_save("rk/ivl", &v, sizeof(v));
    shell_print(sh, "interval %u s", v);
    k_sem_give(&kick);
    return 0;
}

static int set_flag(const struct shell *sh, const char *key, uint8_t *v, const char *arg)
{
    if (strcmp(arg, "on") && strcmp(arg, "off")) {
        shell_error(sh, "on or off");
        return -EINVAL;
    }
    *v = !strcmp(arg, "on");
    int r = nvm_save(key, v, 1);
    if (r) {
        shell_error(sh, "save failed: %d", r);
    }
    return r;
}

static int cmd_display(const struct shell *sh, size_t argc, char **argv)
{
    int r = set_flag(sh, "rk/disp", &cfg.display, argv[1]);
    if (!r) {
        shell_print(sh, "display %s - restart the node (kernel reboot cold)", argv[1]);
    }
    return r;
}

static int cmd_battery(const struct shell *sh, size_t argc, char **argv)
{
    int r = set_flag(sh, "rk/bat", &cfg.battery, argv[1]);
    if (!r) {
        shell_print(sh, "battery %s - restart the node (kernel reboot cold)", argv[1]);
    }
    return r;
}

static int cmd_seconds(const struct shell *sh, size_t argc, char **argv)
{
    int r = set_flag(sh, "rk/sec", &cfg.seconds, argv[1]);
    if (!r && disp_on) {
        display_set_seconds(cfg.seconds);
    }
    return r;
}

static int cmd_capacity(const struct shell *sh, size_t argc, char **argv)
{
    uint32_t v = strtoul(argv[1], NULL, 10);
    if (v < CAP_MIN || v > CAP_MAX) {
        shell_error(sh, "%d..%d mAh", CAP_MIN, CAP_MAX);
        return -EINVAL;
    }
    cfg.capacity_mah = (uint16_t)v;
    int r = nvm_save("rk/cap", &cfg.capacity_mah, sizeof(cfg.capacity_mah));
    if (r) {
        shell_error(sh, "save failed: %d", r);
    } else {
        shell_print(sh, "capacity %u mAh", v);
    }
    return r;
}

static int cmd_iaq(const struct shell *sh, size_t argc, char **argv)
{
    if (!strcmp(argv[1], "save")) {
#ifdef RK_BSEC
        int r = iaq_save();
        shell_print(sh, "BSEC state %s (%d)", r ? "NOT saved" : "saved", r);
        return r;
#else
        shell_error(sh, "no BSEC in this build");
        return -ENOTSUP;
#endif
    }
    if (strcmp(argv[1], "ulp") && strcmp(argv[1], "lp")) {
        shell_error(sh, "ulp, lp or save");
        return -EINVAL;
    }
    // save the BSEC state first: the restart would lose up to 4 h of learning
#ifdef RK_BSEC
    iaq_save();
#endif
    cfg.iaq_lp = !strcmp(argv[1], "lp");
    int r = nvm_save("rk/iaqm", &cfg.iaq_lp, 1);
    if (r) {
        shell_error(sh, "save failed: %d", r);
    } else {
        shell_print(sh, "BSEC %s - restart the node (kernel reboot cold)", cfg.iaq_lp ? "LP 3 s" : "ULP 300 s");
    }
    return r;
}

static int cmd_send(const struct shell *sh, size_t argc, char **argv)
{
    k_sem_give(&kick);
    return 0;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
    shell_print(sh, "address   %02X:%02X:%02X:%02X:%02X:%02X", own_addr[0], own_addr[1], own_addr[2], own_addr[3],
                own_addr[4], own_addr[5]);
    shell_print(sh, "key       %s", cfg.have_key ? "set" : "NOT SET - the node does not send");
    shell_print(sh, "counter   %u (saved %u)", cfg.counter, cfg.saved_counter);
    shell_print(sh, "interval  %u s, measurements since start %u", cfg.interval_s, measurements);
    shell_print(sh, "layout    0x%04x", layout());
    char up[24];
    int64_t up_s = k_uptime_get() / 1000;
    snprintf(up, sizeof(up), "%lldd %02lld:%02lld:%02lld", up_s / 86400, up_s / 3600 % 24, up_s / 60 % 60, up_s % 60);
    uint32_t wf, wp, wn;
    wear_now(&wf, &wp, &wn);
    shell_print(sh, "node      uptime %s, reset %s (%u)", up, rk_reset_cause_text(reset_code), reset_code);
    shell_print(sh, "wear      display %u full, %u partial, NVM writes %u (since start %u), %s %lld s", wf, wp, wn,
                nvm_writes_since_start(), wear_saved_ms ? "saved" : "next save in",
                wear_saved_ms ? (k_uptime_get() - wear_saved_ms) / 1000 : 3600 - k_uptime_get() / 1000);
    uint32_t full = 0, partial = 0;
    int64_t full_ms = -1, partial_ms = -1;
    if (disp_on) {
        display_stats(&full, &partial, &full_ms, &partial_ms);
    }
    shell_print(sh, "display   %s%s, seconds %s, refreshes %u full (last %lld ms), %u partial (last %lld ms)",
                cfg.display ? "on" : "off", cfg.display && !disp_on ? " (NOT READY)" : "", cfg.seconds ? "on" : "off",
                full, full_ms, partial, partial_ms);
    if (cfg.battery) {
        int pct = batt_mv > 0 ? nl_batt_pct(batt_mv) : -1;
        if (cfg.capacity_mah && pct >= 0) {
            shell_print(sh, "battery   %d mV, %d %%, approximately %d of %u mAh", batt_mv, pct,
                        pct * cfg.capacity_mah / 100, cfg.capacity_mah);
        } else {
            shell_print(sh, "battery   %d mV, %d %%, capacity %s", batt_mv, pct,
                        cfg.capacity_mah ? "set" : "not set (rk capacity <mAh>)");
        }
    } else {
        shell_print(sh, "battery   off");
    }
    if (disp.src != NL_SRC_NONE) {
        uint32_t utc = nl_utc_now(disp.utc_at_sync, disp.uptime_at_sync_ms, k_uptime_get());
        struct tm tm;
        nl_local(utc, &disp.tz, &tm);
        shell_print(sh, "time      %04d-%02d-%02d %02d:%02d:%02d local, utc %u, from %s %lld s ago, replies %u, refused %u%s",
                    tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, utc,
                    disp.src == NL_SRC_HUB ? "hub" : "RTC", (k_uptime_get() - disp.uptime_at_sync_ms) / 1000,
                    replies_ok, replies_bad, disp.two_hubs ? ", TWO HUBS" : "");
    } else if (cfg.display) {
        shell_print(sh, "time      no reply yet (refused %u)", replies_bad);
    }
    if (rtc_dev) {
        shell_print(sh, "rtc       %s, reads %u, writes %u, errors %u, last write %s, offsets %s",
                    rtc_on ? "PCF8563 ready" : "not ready", rtc_reads, rtc_writes, rtc_errors,
                    rtc_written ? "this start" : "not since the start", have_tz ? "saved" : "not saved");
    }
    if (!lux_dev) {
        shell_print(sh, "bh1750    not used (not ready at start)");
    } else if (lux_ok) {
        shell_print(sh, "bh1750    %.1f lx  (%s)", (double)lux, lux_dev == lux_cand[1] ? "i2c30" : "i2c22");
    } else {
        shell_print(sh, "bh1750    no value");
    }
    for (size_t i = 0; i < N_AIR; i++) {
        if (!air[i].used) {
            shell_print(sh, "%-9s not used (not ready at start)", air[i].name);
        } else if (!air[i].ok) {
            shell_print(sh, "%-9s no value", air[i].name);
        } else if (air[i].bsec) {
            shell_print(sh, "%-9s %.2f C  %.2f %%  %.2f hPa  (BSEC)", air[i].name, (double)air[i].t,
                        (double)air[i].rh, (double)air[i].p_hpa);
        } else if (air[i].has_press) {
            shell_print(sh, "%-9s %.2f C  %.2f %%  %.2f hPa  (%s %s)", air[i].name, (double)air[i].t,
                        (double)air[i].rh, (double)air[i].p_hpa, air_bus(&air[i]), air[i].dev->name);
        } else {
            shell_print(sh, "%-9s %.2f C  %.2f %%  (%s)", air[i].name, (double)air[i].t, (double)air[i].rh,
                        air_bus(&air[i]));
        }
    }
#ifdef RK_BSEC
    if (bsec_i >= 0) {
        shell_print(sh, "iaq       %s", iaq_info());
        if (iv.at_ms >= 0) {
            char voc[32] = "no VOC (BME690 in ULP)";
            if (iv.has_voc) {
                snprintf(voc, sizeof(voc), iaq_chip() == IAQ_BME690 ? "TVOC eq. %.0f ppb" : "bVOC eq. %.2f ppm",
                         (double)iv.voc);
            }
            shell_print(sh, "          IAQ %.0f (accuracy %u of 3), static IAQ %.0f, CO2 eq. %.0f ppm, %s, "
                            "gas %.1f kOhm, %lld s ago%s%s",
                        (double)iv.iaq, iv.accuracy, (double)iv.static_iaq, (double)iv.co2eq_ppm, voc,
                        (double)(iv.gas_ohm / 1000.0f), (k_uptime_get() - iv.at_ms) / 1000,
                        iv.stabilized ? "" : ", NOT STABILIZED", iv.run_in_done ? "" : ", run-in ongoing");
        } else {
            shell_print(sh, "          no result yet (first after up to %d s)", iaq_period_s());
        }
    } else {
        shell_print(sh, "iaq       %s, mode %s", iaq_info(), cfg.iaq_lp ? "lp" : "ulp");
    }
#else
    shell_print(sh, "iaq       not in this build (no BSEC3, node/README.md)");
#endif
    shell_print(sh, "ds18b20   %d in the layout, %d on the bus (1-Wire master: %s)", ow_used, ow.found_total,
                w1 ? bus_of(w1) : "none");
    for (int i = 0; i < ow.n; i++) {
        if (ow.valid[i]) {
            shell_print(sh, "  ow%d %016llx  %.2f C", i + 1, ow.rom[i], (double)ow.temp_c[i]);
        } else {
            shell_print(sh, "  ow%d %016llx  no value", i + 1, ow.rom[i]);
        }
    }
    return 0;
}

static int cmd_selftest(const struct shell *sh, size_t argc, char **argv)
{
    int r = rk_selftest(rk_ccm_psa);
    shell_print(sh, "selftest: %s (result %d)", r == 0 ? "ok" : "FAILED", r);
    return r;
}

// "rk" subcommands: a dynamic set, thus src/lcdtest.c can add its command
SHELL_SUBCMD_SET_CREATE(rk_cmds, (rk));
SHELL_SUBCMD_ADD((rk), status, NULL, "address, key, counter, sensors", cmd_status, 1, 0);
SHELL_SUBCMD_ADD((rk), key, NULL, "<32 hex characters> key from 'node add' on the hub", cmd_key, 2, 0);
SHELL_SUBCMD_ADD((rk), interval, NULL, "<30..3600> measurement interval in s", cmd_interval, 2, 0);
SHELL_SUBCMD_ADD((rk), send, NULL, "measure and send now", cmd_send, 1, 0);
SHELL_SUBCMD_ADD((rk), selftest, NULL, "AES-CCM against the BTHome example", cmd_selftest, 1, 0);
SHELL_SUBCMD_ADD((rk), display, NULL, "on|off  display and time reply (restart)", cmd_display, 2, 0);
SHELL_SUBCMD_ADD((rk), battery, NULL, "on|off  battery measurement (restart)", cmd_battery, 2, 0);
SHELL_SUBCMD_ADD((rk), seconds, NULL, "on|off  display each second", cmd_seconds, 2, 0);
SHELL_SUBCMD_ADD((rk), iaq, NULL, "ulp|lp|save  BSEC sample period 300 s or 3 s (restart), save the state", cmd_iaq,
                 2, 0);
SHELL_SUBCMD_ADD((rk), capacity, NULL, "<mAh>  capacity of the cell (printed on it)", cmd_capacity, 2, 0);
SHELL_CMD_REGISTER(rk, &rk_cmds, "raumklima node", NULL);

// ------------------------------------------------------------------ main

int main(void)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        LOG_ERR("event=psa_init_failed");
    }
    uint32_t cause = 0;
    if (hwinfo_get_reset_cause(&cause) == 0) {
        hwinfo_clear_reset_cause();   // else the register keeps the causes of older resets
    }
    reset_code = (uint8_t)nl_reset_code(cause);
    int r = settings_subsys_init();
    if (r == 0) {
        r = settings_load();
    }
    if (r) {
        LOG_ERR("event=settings_failed result=%d", r);
    }
    // the counter never goes back: start above anything that was sent before the reset
    cfg.counter = cfg.saved_counter + CTR_STEP;
    save_counter(cfg.counter);
    if (cfg.interval_s < IVL_MIN || cfg.interval_s > IVL_MAX) {
        cfg.interval_s = 60;
    }
    LOG_INF("event=start selftest=%d key=%s counter=%u interval_s=%u reset=%s cause=0x%x", rk_selftest(rk_ccm_psa),
            cfg.have_key ? "set" : "missing", cfg.counter, cfg.interval_s, rk_reset_cause_text(reset_code), cause);
    bool bsec_chip = false;
#ifdef RK_BSEC
    // A BME690 or BME680 for BSEC (only chip ID and variant are read here): then the Zephyr
    // BME680 driver must not touch a chip with ID 0x61. It does not know the BME690 (2026-12-20:
    // 3554 hPa), and it would change the settings of BSEC. Limit: one BME68x/690 per node.
    bsec_chip = iaq_find() != IAQ_NONE;
#endif
    for (size_t i = 0; i < N_AIR; i++) {
        if (i == AIR_BME680 && bsec_chip) {
            continue;
        }
        for (size_t c = 0; c < ARRAY_SIZE(air[i].cand) && !air[i].dev; c++) {
            // ready AND a first plausible measurement: device_is_ready() alone is not enough -
            // the Zephyr BME680 driver was "ready" at 0x76 with a BME280 there (2026-12-05)
            if (air[i].cand[c] && device_is_ready(air[i].cand[c])) {
                air[i].dev = air[i].cand[c];
                air[i].used = true;
                read_air(&air[i]);
                if (!air[i].ok) {
                    LOG_WRN("event=sensor_refused name=%s dev=%s t=%.2f rh=%.2f p=%.2f", air[i].name,
                            air[i].cand[c]->name, (double)air[i].t, (double)air[i].rh, (double)air[i].p_hpa);
                    air[i].dev = NULL;
                    air[i].used = false;
                }
            }
        }
    }
#ifdef RK_BSEC
    if (bsec_chip && iaq_start(cfg.iaq_lp) == 0) {
        bsec_i = iaq_chip() == IAQ_BME690 ? AIR_BME690 : AIR_BME680;
        air[bsec_i].bsec = true;
        air[bsec_i].used = true;
    }
#endif
    for (size_t c = 0; c < ARRAY_SIZE(w1_cand) && !w1; c++) {
        if (device_is_ready(w1_cand[c])) {
            w1 = w1_cand[c];
        }
    }
    if (w1) {
        ow_search(w1, &ow);   // the layout gets the DS18B20 that are there at start
        ow_used = ow.n;
    }
    for (size_t c = 0; c < ARRAY_SIZE(lux_cand) && !lux_dev; c++) {
        if (lux_cand[c] && device_is_ready(lux_cand[c]) && sensor_sample_fetch(lux_cand[c]) == 0) {
            lux_dev = lux_cand[c];
        }
    }
    rtc_on = rtc_dev && device_is_ready(rtc_dev);
    LOG_INF("event=devices sht45=%d bme280=%d bme680=%d bme690=%d bh1750=%d rtc=%d w1=%s ds18b20=%d layout=0x%04x",
            air[0].used, air[1].used, air[AIR_BME680].used, air[AIR_BME690].used, lux_dev != NULL, rtc_on, w1 ? w1->name : "none", ow_used,
            layout());
    if (cfg.battery && battery_init() != 0) {
        cfg.battery = 0;   // no reading: not in the layout
    }
    if (cfg.display) {
        disp_on = display_start(cfg.seconds) == 0;
        if (disp_on) {
            update_display();
        }
    }
    LOG_INF("event=options display=%d battery=%d seconds=%d", disp_on, cfg.battery, cfg.seconds);
    radio_init();
    bt_le_scan_cb_register(&scan_cb);
    LOG_INF("event=address addr=%02X:%02X:%02X:%02X:%02X:%02X", own_addr[0], own_addr[1], own_addr[2], own_addr[3],
            own_addr[4], own_addr[5]);
    for (;;) {
        rtc_read();
        measure();
        update_display();
        send_measurement();
        update_display();
        if (nl_hour_due(wear_saved_ms, k_uptime_get())) {
            wear_save();   // once per hour (Thomas, 2026-12-20)
        }
        k_sem_take(&kick, K_SECONDS(cfg.interval_s));
    }
    return 0;
}
