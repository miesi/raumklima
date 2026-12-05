// raumklima node (../protocol/README.md, node/README.md).
// Each interval: air sensors, DS18B20, battery -> BTHome objects -> encrypt -> 3 extended
// advertising packets. With the display on: then scan for the time reply of the hub.
#include <stdlib.h>
#include <string.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>

#include <psa/crypto.h>

#include "battery.h"
#include "display.h"
#include "nodelogic.h"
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
    float t, rh, p_hpa;
} air_t;

#define AIR_DEV(label) COND_CODE_1(DT_NODE_EXISTS(DT_NODELABEL(label)), (DEVICE_DT_GET(DT_NODELABEL(label))), (NULL))

static air_t air[] = {
    {"sht45", NULL, {AIR_DEV(sht45), AIR_DEV(sht45_b)}, RK_LAYOUT_SHT4X, false},
    {"bme280", NULL, {AIR_DEV(bme280_76), AIR_DEV(bme280_77), AIR_DEV(bme280_76b), AIR_DEV(bme280_77b)},
     RK_LAYOUT_BME280, true},
    {"bme680", NULL, {AIR_DEV(bme680_76), AIR_DEV(bme680_77), AIR_DEV(bme680_76b), AIR_DEV(bme680_77b)},
     RK_LAYOUT_BME680, true},
};
#define N_AIR ARRAY_SIZE(air)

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
} cfg = {.interval_s = 60};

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
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(rk, "rk", NULL, set_cb, NULL, NULL);

static void save_counter(uint32_t v)
{
    cfg.saved_counter = v;
    int r = settings_save_one("rk/ctr", &v, sizeof(v));
    if (r) {
        LOG_ERR("event=save_failed what=counter result=%d", r);
    }
}

// ------------------------------------------------------------------ measurement

static void read_air(air_t *a)
{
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
    }
}

static void measure(void)
{
    for (size_t i = 0; i < N_AIR; i++) {
        read_air(&air[i]);
    }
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
    uint16_t l = (uint16_t)(ow_used << RK_LAYOUT_OW_SHIFT);
    if (cfg.battery) {
        l |= RK_LAYOUT_BATTERY;
    }
    if (disp_on) {
        l |= RK_LAYOUT_WANT_TIME;   // the hub replies with the time only to this flag
    }
    for (size_t i = 0; i < N_AIR; i++) {
        if (air[i].used) {
            l |= air[i].bit;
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
    if (cfg.battery) {
        n += rk_bthome_put(b + n, len - n, RK_OBJ_VOLTAGE, batt_mv / 1000.0, batt_mv > 0);
    }
    n += rk_bthome_put(b + n, len - n, RK_OBJ_LAYOUT, layout(), true);
    return n;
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
            disp.synced = true;
            disp.utc_at_sync = t.utc;
            disp.uptime_at_sync_ms = m.rx_ms;
            disp.tz = t;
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
    uint8_t objs[48], svc[72];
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
    disp.n_ow = MIN(ow_used, DISP_OW_MAX);
    for (int i = 0; i < disp.n_ow; i++) {
        disp.ow_ok[i] = i < ow.n && ow.valid[i];
        disp.ow_t[i] = ow.temp_c[i];
    }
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
    int r = settings_save_one("rk/key", k, sizeof(k));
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
    settings_save_one("rk/ivl", &v, sizeof(v));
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
    int r = settings_save_one(key, v, 1);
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
    int r = settings_save_one("rk/cap", &cfg.capacity_mah, sizeof(cfg.capacity_mah));
    if (r) {
        shell_error(sh, "save failed: %d", r);
    } else {
        shell_print(sh, "capacity %u mAh", v);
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
    shell_print(sh, "display   %s%s, seconds %s", cfg.display ? "on" : "off",
                cfg.display && !disp_on ? " (NOT READY)" : "", cfg.seconds ? "on" : "off");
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
    if (disp.synced) {
        uint32_t utc = nl_utc_now(disp.utc_at_sync, disp.uptime_at_sync_ms, k_uptime_get());
        struct tm tm;
        nl_local(utc, &disp.tz, &tm);
        shell_print(sh, "time      %04d-%02d-%02d %02d:%02d:%02d local, utc %u, last reply %lld s ago, replies %u, refused %u%s",
                    tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, utc,
                    (k_uptime_get() - disp.uptime_at_sync_ms) / 1000, replies_ok, replies_bad,
                    disp.two_hubs ? ", TWO HUBS" : "");
    } else if (cfg.display) {
        shell_print(sh, "time      no reply yet (refused %u)", replies_bad);
    }
    for (size_t i = 0; i < N_AIR; i++) {
        if (!air[i].used) {
            shell_print(sh, "%-9s not used (not ready at start)", air[i].name);
        } else if (!air[i].ok) {
            shell_print(sh, "%-9s no value", air[i].name);
        } else if (air[i].has_press) {
            shell_print(sh, "%-9s %.2f C  %.2f %%  %.2f hPa  (%s %s)", air[i].name, (double)air[i].t,
                        (double)air[i].rh, (double)air[i].p_hpa, air_bus(&air[i]), air[i].dev->name);
        } else {
            shell_print(sh, "%-9s %.2f C  %.2f %%  (%s)", air[i].name, (double)air[i].t, (double)air[i].rh,
                        air_bus(&air[i]));
        }
    }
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
SHELL_SUBCMD_ADD((rk), capacity, NULL, "<mAh>  capacity of the cell (printed on it)", cmd_capacity, 2, 0);
SHELL_CMD_REGISTER(rk, &rk_cmds, "raumklima node", NULL);

// ------------------------------------------------------------------ main

int main(void)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        LOG_ERR("event=psa_init_failed");
    }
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
    LOG_INF("event=start selftest=%d key=%s counter=%u interval_s=%u", rk_selftest(rk_ccm_psa),
            cfg.have_key ? "set" : "missing", cfg.counter, cfg.interval_s);
    for (size_t i = 0; i < N_AIR; i++) {
        for (size_t c = 0; c < ARRAY_SIZE(air[i].cand) && !air[i].dev; c++) {
            // ready AND a first measurement: device_is_ready() alone is not enough - the Zephyr
            // BME680 driver was "ready" at 0x76 with a BME280 there (2026-12-05)
            if (air[i].cand[c] && device_is_ready(air[i].cand[c]) && sensor_sample_fetch(air[i].cand[c]) == 0) {
                air[i].dev = air[i].cand[c];
            }
        }
        air[i].used = air[i].dev != NULL;
    }
    for (size_t c = 0; c < ARRAY_SIZE(w1_cand) && !w1; c++) {
        if (device_is_ready(w1_cand[c])) {
            w1 = w1_cand[c];
        }
    }
    if (w1) {
        ow_search(w1, &ow);   // the layout gets the DS18B20 that are there at start
        ow_used = ow.n;
    }
    LOG_INF("event=devices sht45=%d bme280=%d bme680=%d w1=%s ds18b20=%d layout=0x%04x", air[0].used,
            air[1].used, air[2].used, w1 ? w1->name : "none", ow_used, layout());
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
        measure();
        update_display();
        send_measurement();
        update_display();
        k_sem_take(&kick, K_SECONDS(cfg.interval_s));
    }
    return 0;
}
