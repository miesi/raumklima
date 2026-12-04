// raumklima node, protocol v0 (../protocol/README.md, node/README.md).
// Each interval: SHT45 + DS18B20 -> BTHome objects -> encrypt -> 3 extended advertising packets.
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

#include "ow.h"
#include "rk_bthome.h"

LOG_MODULE_REGISTER(rk, LOG_LEVEL_INF);

#define REPEATS 3
#define GAP_MIN_MS 50
#define GAP_MAX_MS 150
#define CTR_STEP 1000          // counter: +1000 at start, save each 1000 measurements
#define SEARCH_EVERY 10        // 1-Wire search each 10 measurements
#define IVL_MIN 30
#define IVL_MAX 3600

static const struct device *const sht = DEVICE_DT_GET(DT_NODELABEL(sht45));
static const struct device *const w1 = DEVICE_DT_GET(DT_NODELABEL(w1_bus));

static struct {
    uint8_t key[RK_KEY_LEN];
    bool have_key;
    uint32_t counter;
    uint32_t saved_counter;
    uint32_t interval_s;
} cfg = {.interval_s = 60};

static K_SEM_DEFINE(kick, 0, 1);       // measure now (shell "rk send", new interval)
static K_SEM_DEFINE(adv_sent, 0, 1);
static struct bt_le_ext_adv *adv;
static uint8_t own_addr[6];            // identity address, most significant byte first
static ow_state_t ow;
static bool sht_ok;
static float sht_t, sht_rh;
static uint32_t measurements;

// ------------------------------------------------------------------ settings ("rk/...")

static int set_cb(const char *name, size_t len, settings_read_cb read_cb, void *arg)
{
    if (!strcmp(name, "key") && len == RK_KEY_LEN) {
        cfg.have_key = read_cb(arg, cfg.key, RK_KEY_LEN) == RK_KEY_LEN;
    } else if (!strcmp(name, "ctr") && len == sizeof(uint32_t)) {
        read_cb(arg, &cfg.saved_counter, sizeof(uint32_t));
    } else if (!strcmp(name, "ivl") && len == sizeof(uint32_t)) {
        read_cb(arg, &cfg.interval_s, sizeof(uint32_t));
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

static void read_sht(void)
{
    struct sensor_value t, h;
    sht_ok = device_is_ready(sht) && sensor_sample_fetch(sht) == 0 &&
             sensor_channel_get(sht, SENSOR_CHAN_AMBIENT_TEMP, &t) == 0 &&
             sensor_channel_get(sht, SENSOR_CHAN_HUMIDITY, &h) == 0;
    if (sht_ok) {
        sht_t = sensor_value_to_float(&t);
        sht_rh = sensor_value_to_float(&h);
    }
}

static void measure(void)
{
    read_sht();
    if (device_is_ready(w1)) {
        if (measurements % SEARCH_EVERY == 0) {
            ow_search(w1, &ow);
        }
        ow_measure(w1, &ow);
    }
    measurements++;
}

// objects in the order of protocol/README.md: temperature (SHT4x, then DS18B20), humidity
static size_t make_objects(uint8_t *b, size_t len)
{
    size_t n = 0;
    n += rk_bthome_put(b + n, len - n, RK_OBJ_TEMPERATURE, sht_t, sht_ok);
    for (int i = 0; i < ow.n; i++) {
        n += rk_bthome_put(b + n, len - n, RK_OBJ_TEMPERATURE, ow.temp_c[i], ow.valid[i]);
    }
    n += rk_bthome_put(b + n, len - n, RK_OBJ_HUMIDITY, sht_rh, sht_ok);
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

static void send_measurement(void)
{
    if (!cfg.have_key) {
        LOG_WRN("event=no_key hint=\"rk key <32 hex characters> from 'node add' on the hub\"");
        return;
    }
    uint8_t objs[32], svc[64];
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
    if (sht_ok) {
        shell_print(sh, "sht45     %.2f C  %.2f %%", (double)sht_t, (double)sht_rh);
    } else {
        shell_print(sh, "sht45     no value");
    }
    shell_print(sh, "ds18b20   %d used, %d on the bus", ow.n, ow.found_total);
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

SHELL_STATIC_SUBCMD_SET_CREATE(rk_cmds,
    SHELL_CMD_ARG(status, NULL, "address, key, counter, sensors", cmd_status, 1, 0),
    SHELL_CMD_ARG(key, NULL, "<32 hex characters> key from 'node add' on the hub", cmd_key, 2, 0),
    SHELL_CMD_ARG(interval, NULL, "<30..3600> measurement interval in s", cmd_interval, 2, 0),
    SHELL_CMD_ARG(send, NULL, "measure and send now", cmd_send, 1, 0),
    SHELL_CMD_ARG(selftest, NULL, "AES-CCM against the BTHome example", cmd_selftest, 1, 0),
    SHELL_SUBCMD_SET_END);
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
    LOG_INF("event=devices sht45=%d ds2484=%d", device_is_ready(sht), device_is_ready(w1));
    radio_init();
    LOG_INF("event=address addr=%02X:%02X:%02X:%02X:%02X:%02X", own_addr[0], own_addr[1], own_addr[2], own_addr[3],
            own_addr[4], own_addr[5]);
    for (;;) {
        measure();
        send_measurement();
        k_sem_take(&kick, K_SECONDS(cfg.interval_s));
    }
    return 0;
}
