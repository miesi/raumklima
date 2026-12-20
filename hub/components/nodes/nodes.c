#include "nodes.h"

#include <string.h>
#include <time.h>

#include "appcfg.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "health.h"
#include "host/ble_hs.h"
#include "metrics.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "timesync.h"

static const char *TAG = "nodes";

// Scan interval 100 ms (units of 0.625 ms), window 100 %: test 2026-12-05 (10 min each, node
// at -70 dBm): 50 % gave 17 % of the packets and lost 6 of 10 measurements, 100 % gave 83 % and
// lost none. The Wi-Fi ping to the hub was the same (2.0 % / 1.9 % loss, 77 / 74 ms).
#define SCAN_ITVL 160
#define QUEUE_LEN 16
#define SVC_MAX (RK_OBJ_BYTES_MAX + 16)   // + UUID, device information, counter, MIC
#define TASK_WAIT_US (10LL * 1000 * 1000)
// time reply (protocol/README.md "Time reply"): 1 s at 100 ms, advertising instance 0
#define REPLY_INSTANCE 0
#define REPLY_ITVL 160          // 0.625 ms units: 100 ms
#define REPLY_DURATION 100      // 10 ms units: 1 s (the node got it after 57 to 196 ms)

typedef struct {
    uint8_t addr[6];          // as printed (most significant byte first)
    int8_t rssi;
    uint8_t len;
    uint8_t svc[SVC_MAX];     // service data from the UUID on
} pkt_t;

typedef struct {
    uint8_t addr[6];
    char name[NODES_NAME_LEN];
    uint8_t key[RK_KEY_LEN];
} stored_t;

typedef struct {
    stored_t cfg;
    rk_replay_t rp;
    nodes_info_t info;
    nodes_keys_t keys;   // metric keys and the packets without them (sensor removed)
} node_t;

static SemaphoreHandle_t s_lock;
// PSRAM: 8 nodes with their key lists are about 7 kB (internal heap free is about 30 kB)
EXT_RAM_BSS_ATTR static node_t s_nodes[NODES_MAX];
static int s_n;
static nodes_unknown_t s_unknown[NODES_UNKNOWN_MAX];
static int s_n_unknown;
static QueueHandle_t s_q;
static nodes_status_t s_st;
static int64_t s_start_us;
static int s_window_pct = 100;   // scan window in % of SCAN_ITVL, console "node window"
static bool s_adv_ready;          // reply instance configured (host synced)
static uint8_t s_own_addr[6];     // public address, most significant byte first (nonce of the reply)

// ---------------------------------------------------------------- registry (NVS)

static esp_err_t save(void)
{
    stored_t buf[NODES_MAX];
    for (int i = 0; i < s_n; i++) {
        buf[i] = s_nodes[i].cfg;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open("nodes", NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = s_n ? nvs_set_blob(h, "reg", buf, s_n * sizeof(stored_t)) : nvs_erase_key(h, "reg");
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

static void load(void)
{
    stored_t buf[NODES_MAX];
    size_t len = sizeof(buf);
    nvs_handle_t h;
    if (nvs_open("nodes", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(h, "reg", buf, &len) == ESP_OK && len % sizeof(stored_t) == 0) {
        s_n = len / sizeof(stored_t);
        for (int i = 0; i < s_n; i++) {
            memset(&s_nodes[i], 0, sizeof(s_nodes[i]));
            s_nodes[i].cfg = buf[i];
            memcpy(s_nodes[i].info.addr, buf[i].addr, 6);
            strlcpy(s_nodes[i].info.name, buf[i].name, sizeof(s_nodes[i].info.name));
        }
    }
    nvs_close(h);
}

static int find_addr(const uint8_t addr[6])
{
    for (int i = 0; i < s_n; i++) {
        if (memcmp(s_nodes[i].cfg.addr, addr, 6) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_name(const char *name)
{
    for (int i = 0; i < s_n; i++) {
        if (strcmp(s_nodes[i].cfg.name, name) == 0) {
            return i;
        }
    }
    return -1;
}

esp_err_t nodes_add(const uint8_t addr[6], const char *name, uint8_t key_out[RK_KEY_LEN])
{
    if (!nodes_name_ok(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = find_addr(addr);
    if (i < 0) {
        i = find_name(name);
    }
    if (i < 0) {
        if (s_n >= NODES_MAX) {
            xSemaphoreGive(s_lock);
            return ESP_ERR_NO_MEM;
        }
        i = s_n++;
    }
    node_t *n = &s_nodes[i];
    memset(n, 0, sizeof(*n));
    memcpy(n->cfg.addr, addr, 6);
    strlcpy(n->cfg.name, name, sizeof(n->cfg.name));
    esp_fill_random(n->cfg.key, RK_KEY_LEN);   // RF on (Wi-Fi): true random numbers
    memcpy(key_out, n->cfg.key, RK_KEY_LEN);
    memcpy(n->info.addr, addr, 6);
    strlcpy(n->info.name, name, sizeof(n->info.name));
    esp_err_t err = save();
    xSemaphoreGive(s_lock);
    char a[18];
    nodes_addr_format(addr, a, sizeof(a));
    ESP_LOGI(TAG, "event=node_added name=%s addr=%s", name, a);
    return err;
}

esp_err_t nodes_set_key(const char *name, const uint8_t key[RK_KEY_LEN])
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = find_name(name);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (i >= 0) {
        memcpy(s_nodes[i].cfg.key, key, RK_KEY_LEN);
        s_nodes[i].rp = (rk_replay_t){0};
        err = save();
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t nodes_del(const char *name)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = find_name(name);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (i >= 0) {
        memmove(&s_nodes[i], &s_nodes[i + 1], (s_n - i - 1) * sizeof(node_t));
        s_n--;
        err = save();
    }
    xSemaphoreGive(s_lock);
    return err;
}

int nodes_list(nodes_info_t *out, int max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_n < max ? s_n : max;
    for (int i = 0; i < n; i++) {
        out[i] = s_nodes[i].info;
    }
    xSemaphoreGive(s_lock);
    return n;
}

int nodes_unknown(nodes_unknown_t *out, int max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_n_unknown < max ? s_n_unknown : max;
    memcpy(out, s_unknown, n * sizeof(*out));
    xSemaphoreGive(s_lock);
    return n;
}

void nodes_get_status(nodes_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

// ---------------------------------------------------------------- packet handling (task)

static void unknown_seen(const pkt_t *p)
{
    int i;
    for (i = 0; i < s_n_unknown; i++) {
        if (memcmp(s_unknown[i].addr, p->addr, 6) == 0) {
            break;
        }
    }
    if (i == s_n_unknown) {
        if (s_n_unknown >= NODES_UNKNOWN_MAX) {
            return;
        }
        s_n_unknown++;
        memset(&s_unknown[i], 0, sizeof(s_unknown[i]));
        memcpy(s_unknown[i].addr, p->addr, 6);
        char a[18];
        nodes_addr_format(p->addr, a, sizeof(a));
        ESP_LOGI(TAG, "event=node_unknown addr=%s rssi=%d hint=\"node add %s <name>\"", a, p->rssi, a);
    }
    s_unknown[i].rssi = p->rssi;
    s_unknown[i].last_us = esp_timer_get_time();
    s_unknown[i].packets++;
}

// protocol/README.md "Time reply": only the primary hub with a time sync replies, once for each
// new counter of a node that wants it (layout bit 15). One advertising instance: a reply to another node replaces the running one.
static void send_reply(const uint8_t key[RK_KEY_LEN], uint32_t ctr, const char *name)
{
    appcfg_t c;
    appcfg_get(&c);
    timesync_status_t ts;
    timesync_get_status(&ts);
    if (!s_adv_ready || c.role != APPCFG_ROLE_PRIMARY || !ts.synced) {
        return;
    }
    rk_time_t t;
    nodes_time_info((int64_t)time(NULL), &t);
    uint8_t ad[2 + 40];
    size_t sl = rk_time_reply_make(key, s_own_addr, ctr, &t, ad + 2, sizeof(ad) - 2, rk_ccm_psa);
    int rc = -1;
    if (sl) {
        ad[0] = (uint8_t)(sl + 1);   // AD length: type + data
        ad[1] = BLE_HS_ADV_TYPE_SVC_DATA_UUID16;
        if (ble_gap_ext_adv_active(REPLY_INSTANCE)) {
            ble_gap_ext_adv_stop(REPLY_INSTANCE);
        }
        struct os_mbuf *m = os_msys_get_pkthdr(sizeof(ad), 0);
        rc = m ? os_mbuf_append(m, ad, sl + 2) : BLE_HS_ENOMEM;
        if (rc == 0) {
            rc = ble_gap_ext_adv_set_data(REPLY_INSTANCE, m);   // takes the mbuf, also on an error
        } else if (m) {
            os_mbuf_free_chain(m);
        }
        if (rc == 0) {
            rc = ble_gap_ext_adv_start(REPLY_INSTANCE, REPLY_DURATION, 0);
        }
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (rc == 0) {
        s_st.replies++;
    } else {
        s_st.reply_errors++;
        s_st.reply_rc = rc;
    }
    xSemaphoreGive(s_lock);
    if (rc != 0) {
        ESP_LOGW(TAG, "event=reply_failed name=%s rc=%d", name, rc);
    } else {
        ESP_LOGD(TAG, "event=reply name=%s counter=%lu", name, (unsigned long)ctr);
    }
}

static void handle(const pkt_t *p)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int i = find_addr(p->addr);
    if (i < 0) {
        unknown_seen(p);
        xSemaphoreGive(s_lock);
        return;
    }
    node_t *n = &s_nodes[i];
    uint8_t key[RK_KEY_LEN];
    memcpy(key, n->cfg.key, sizeof(key));
    char name[NODES_NAME_LEN];
    strlcpy(name, n->cfg.name, sizeof(name));
    xSemaphoreGive(s_lock);

    uint8_t objs[SVC_MAX];
    size_t on = sizeof(objs);
    uint32_t ctr = 0;
    int r = rk_bthome_decrypt(key, p->addr, p->svc, p->len, objs, &on, &ctr, rk_ccm_psa);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    i = find_addr(p->addr);   // the registry can change while we decrypt
    if (i < 0) {
        xSemaphoreGive(s_lock);
        return;
    }
    n = &s_nodes[i];
    if (r != 0) {
        n->info.mic_errors++;
        xSemaphoreGive(s_lock);
        memset(key, 0, sizeof(key));
        ESP_LOGW(TAG, "event=packet_refused name=%s result=%d hint=\"other key or changed data\"", name, r);
        return;
    }
    bool had = n->rp.have;
    uint32_t last = n->rp.last;
    if (!rk_replay_accept(&n->rp, ctr)) {
        if (had && ctr == last) {
            n->info.repeats++;
        } else {
            n->info.old++;
            ESP_LOGW(TAG, "event=old_counter name=%s counter=%lu last=%lu", name, (unsigned long)ctr,
                     (unsigned long)last);
        }
        xSemaphoreGive(s_lock);
        memset(key, 0, sizeof(key));
        return;
    }
    n->info.missed += nodes_missed(had, last, ctr);
    n->info.seen = true;
    n->info.last_us = esp_timer_get_time();
    n->info.rssi = p->rssi;
    n->info.counter = ctr;
    n->info.rx++;
    nodes_level_t was = n->info.level;
    n->info.level = NODES_OK;
    xSemaphoreGive(s_lock);

    if (was != NODES_OK) {
        ESP_LOGI(TAG, "event=node_back name=%s", name);
    }
    static rk_obj_t o[RK_OBJS_MAX];   // static: only this task uses it
    int k = rk_bthome_parse(objs, on, o, RK_OBJS_MAX);
    if (k > 0 && nodes_wants_time(o, k)) {
        send_reply(key, ctr, name);
    }
    memset(key, 0, sizeof(key));
    if (k < 0) {
        ESP_LOGW(TAG, "event=parse_failed name=%s result=%d", name, k);
        return;
    }
    static nodes_metric_t m[NODES_KEYS_MAX];   // static: only this task uses it, keeps the stack small
    int nm = nodes_metrics(name, o, k, m, NODES_KEYS_MAX);
    if (nm < 0) {
        ESP_LOGW(TAG, "event=layout_mismatch name=%s objects=%d", name, k);
        return;
    }
    for (int j = 0; j < nm; j++) {
        if (strlen(m[j].key) >= METRIC_KEY_LEN) {
            continue;
        }
        if (m[j].state) {
            metrics_publish_state(m[j].key, m[j].value);
        } else {
            metrics_publish(m[j].key, m[j].value);
        }
    }
    // a key that is not in NODES_DROP_AFTER packets in sequence: the sensor is gone
    static char drop[NODES_KEYS_MAX][48];
    int nd = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    i = find_addr(p->addr);
    if (i >= 0) {
        nd = nodes_keys_update(&s_nodes[i].keys, m, nm, drop, NODES_KEYS_MAX);
    }
    xSemaphoreGive(s_lock);
    for (int j = 0; j < nd; j++) {
        bool was = metrics_remove(drop[j]);
        ESP_LOGI(TAG, "event=metric_removed name=%s key=%s packets_without=%d found=%d", name, drop[j],
                 NODES_DROP_AFTER, was);
    }
    char key_s[METRIC_KEY_LEN];
    snprintf(key_s, sizeof(key_s), "%s.rssi_dbm", name);
    metrics_publish_state(key_s, p->rssi);
    snprintf(key_s, sizeof(key_s), "%s.counter", name);
    metrics_publish_state(key_s, (float)ctr);
}

void nodes_warnings(char *buf, size_t len)
{
    buf[0] = '\0';
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n; i++) {
        const nodes_info_t *in = &s_nodes[i].info;
        if (in->level == NODES_OK) {
            continue;
        }
        long min = (long)((now - (in->seen ? in->last_us : s_start_us)) / 60000000);
        size_t l = strlen(buf);
        snprintf(buf + l, len - l, "%s%s: %s %ld min%s", l ? "; " : "", in->name, in->seen ? "no data" : "never seen",
                 min, in->level == NODES_ALARM ? " (ALARM)" : "");
    }
    xSemaphoreGive(s_lock);
}

static void check_silence(void)
{
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n; i++) {
        nodes_info_t *in = &s_nodes[i].info;
        // before the first packet: count from the start of the hub
        nodes_level_t lv = nodes_silence(now - (in->seen ? in->last_us : s_start_us));
        if (lv > in->level) {
            in->level = lv;
            if (lv == NODES_ALARM) {
                ESP_LOGE(TAG, "event=node_silent level=alarm name=%s minutes=30", in->name);
            } else {
                ESP_LOGW(TAG, "event=node_silent level=warning name=%s minutes=10", in->name);
            }
        }
    }
    xSemaphoreGive(s_lock);
}

static void task(void *arg)
{
    health_id_t hid = health_register("nodes");
    static pkt_t p;   // static: keeps the task stack small
    for (;;) {
        health_alive(hid, TASK_WAIT_US);
        if (xQueueReceive(s_q, &p, pdMS_TO_TICKS(TASK_WAIT_US / 1000)) == pdTRUE) {
            handle(&p);
        }
        check_silence();
    }
}

// ---------------------------------------------------------------- NimBLE (host task)

static int gap_event(struct ble_gap_event *ev, void *arg);

static void scan_start(void)
{
    uint8_t own;
    if (ble_hs_id_infer_auto(0, &own) != 0) {
        own = BLE_OWN_ADDR_PUBLIC;
    }
    uint16_t win = (uint16_t)(SCAN_ITVL * s_window_pct / 100);
    struct ble_gap_ext_disc_params pr = {.itvl = SCAN_ITVL, .window = win, .passive = 1};
    // no duplicate filter: the node sends each measurement 3 times, the counter sorts it out
    int rc = ble_gap_ext_disc(own, 0, 0, 0, BLE_HCI_SCAN_FILT_NO_WL, 0, &pr, NULL, gap_event, NULL);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.scan_rc = rc;
    s_st.scanning = rc == 0;
    xSemaphoreGive(s_lock);
    if (rc != 0) {
        ESP_LOGE(TAG, "event=scan_failed rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "event=scan_started itvl_ms=%d window_ms=%d", SCAN_ITVL * 5 / 8, win * 5 / 8);
    }
}

// Finds the BTHome service data (AD type 0x16, UUID D2 FC). Returns its length, 0 if none.
static size_t find_bthome(const uint8_t *d, size_t len, const uint8_t **svc)
{
    size_t i = 0;
    while (i + 1 < len) {
        size_t l = d[i];
        if (l == 0 || i + 1 + l > len) {
            return 0;
        }
        if (d[i + 1] == BLE_HS_ADV_TYPE_SVC_DATA_UUID16 && l >= 3 && d[i + 2] == (RK_BTHOME_UUID & 0xFF) &&
            d[i + 3] == (RK_BTHOME_UUID >> 8)) {
            *svc = d + i + 2;
            return l - 1;
        }
        i += 1 + l;
    }
    return 0;
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    if (ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        scan_start();
        return 0;
    }
    if (ev->type != BLE_GAP_EVENT_EXT_DISC) {
        return 0;
    }
    const struct ble_gap_ext_disc_desc *d = &ev->ext_disc;
    if (d->data_status != BLE_GAP_EXT_ADV_DATA_STATUS_COMPLETE) {
        return 0;
    }
    const uint8_t *svc;
    size_t sl = find_bthome(d->data, d->length_data, &svc);
    if (!sl || sl > SVC_MAX) {
        return 0;
    }
    pkt_t p = {.rssi = d->rssi, .len = (uint8_t)sl};
    for (int i = 0; i < 6; i++) {
        p.addr[i] = d->addr.val[5 - i];   // NimBLE keeps the address least significant byte first
    }
    memcpy(p.svc, svc, sl);
    bool full = xQueueSend(s_q, &p, 0) != pdTRUE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.adv_seen++;
    if (full) {
        s_st.queue_full++;
    }
    xSemaphoreGive(s_lock);
    return 0;
}

esp_err_t nodes_set_window(int pct)
{
    if (pct < 10 || pct > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    s_window_pct = pct;
    if (ble_gap_disc_active()) {
        ble_gap_disc_cancel();
    }
    scan_start();
    return ESP_OK;
}

int nodes_window(void)
{
    return s_window_pct;
}

// advertising instance for the time reply: non-connectable, non-scannable extended
// advertising with the public address (its bytes are in the nonce of the reply)
static void reply_configure(void)
{
    uint8_t a[6];
    int rc = ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, a, NULL);
    if (rc == 0) {
        for (int i = 0; i < 6; i++) {
            s_own_addr[i] = a[5 - i];   // NimBLE: least significant byte first
        }
        struct ble_gap_ext_adv_params pr = {
            .own_addr_type = BLE_OWN_ADDR_PUBLIC,
            .itvl_min = REPLY_ITVL,
            .itvl_max = REPLY_ITVL,
            .channel_map = 0x07,   // all 3 primary channels
            .primary_phy = BLE_HCI_LE_PHY_1M,
            .secondary_phy = BLE_HCI_LE_PHY_1M,
            .tx_power = 127,       // no preference
            .sid = 1,
        };
        rc = ble_gap_ext_adv_configure(REPLY_INSTANCE, &pr, NULL, NULL, NULL);
    }
    s_adv_ready = rc == 0;
    if (rc != 0) {
        ESP_LOGE(TAG, "event=reply_configure_failed rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "event=reply_ready addr=%02X:%02X:%02X:%02X:%02X:%02X", s_own_addr[0], s_own_addr[1],
                 s_own_addr[2], s_own_addr[3], s_own_addr[4], s_own_addr[5]);
    }
}

static void on_sync(void)
{
    reply_configure();
    scan_start();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "event=ble_reset reason=%d", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();   // returns only after nimble_port_stop()
    nimble_port_freertos_deinit();
}

esp_err_t nodes_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_q = xQueueCreate(QUEUE_LEN, sizeof(pkt_t));
    if (!s_lock || !s_q) {
        return ESP_ERR_NO_MEM;
    }
    s_start_us = esp_timer_get_time();
    load();
    ESP_LOGI(TAG, "event=loaded nodes=%d", s_n);
    if (psa_crypto_init() != PSA_SUCCESS) {
        ESP_LOGE(TAG, "event=psa_init_failed");
        return ESP_FAIL;
    }
    if (xTaskCreate(task, "nodes", 4096, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "event=nimble_init_failed err=%s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}
