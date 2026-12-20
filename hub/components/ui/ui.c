// E-paper UI.
//
// Rendering: LVGL renders the whole 792 x 272 frame into a 1 bpp buffer
// (LV_DISPLAY_RENDER_MODE_FULL, LV_COLOR_FORMAT_I1). The frame goes to the panel in one go
// (~27 kB per RAM, a few ms of SPI); the SSD1683 compares it with the previous frame and
// moves only the pixels that changed (partial refresh). Every UI_FULL_EVERY partial
// refreshes, or on OK, a full refresh clears ghosting.
//
// Update policy: once per minute at the minute boundary, immediately on a key press, and
// shortly after network or time events. Only this task touches LVGL.
#include "ui.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "app_events.h"
#include "appcfg.h"
#include "board.h"
#include "console_cmds.h"
#include "epd.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "fonts.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "health.h"
#include "knx.h"
#include "nodes.h"
#include "rk_bthome.h"
#include "knx_proto.h"
#include "lvgl.h"
#include "metrics.h"
#include "ui_table.h"
#include "netmgr.h"
#include "nvs.h"
#include "sched.h"
#include "sensors.h"
#include "timesync.h"

static const char *TAG = "ui";

#define UI_FULL_EVERY     30      // partial refreshes between two full refreshes
#define UI_EVENT_SETTLE_MS 1500   // coalesce bursts of network events

typedef enum { MSG_KEY, MSG_REDRAW } msg_type_t;
typedef struct {
    msg_type_t type;
    app_key_event_t key;
} ui_msg_t;

static QueueHandle_t s_q;
static lv_display_t *s_disp;
static uint8_t *s_frame;          // last frame rendered by LVGL, without palette
static uint8_t *s_shown;          // last frame sent to the panel
static int s_stride;
static bool s_frame_new;
static int s_partials_since_full = UI_FULL_EVERY;   // first frame is a full refresh
static bool s_force_full;
static int s_page;
static int s_sub, s_sub_count = 1;
// e-paper refreshes before this start (NVS "ui"/"epd_life", docs/plan.md "Wear counters of the hub")
static uint32_t s_life[2];   // full, partial
static int64_t s_life_saved_us;
#define LIFE_SAVE_US (3600LL * 1000000)   // Thomas 2026-12-20: once per hour   // sub-page of a detail page (docs/plan.md "Sub-pages")

#define CO2_BACK_STREAK 12          // plausible SCD4x readings (1 min) before the tile trusts it again
static bool s_co2_from_scd = true;
static uint32_t s_co2_faults_seen;

// --- page model ---

// order: overview, network, time, one page per sensor, system (last)
enum { PAGE_OVERVIEW, PAGE_NETWORK, PAGE_TIME, PAGE_SYSTEM, PAGE_FIXED_COUNT };

// The KNX page exists while at least one "listen" group address is configured.
static bool knx_page(void)
{
    static knx_ga_info_t g[KNX_GA_MAX];
    int n = knx_ga_list(g, KNX_GA_MAX);
    for (int i = 0; i < n; i++) {
        if (g[i].dir == KNX_LISTEN) {
            return true;
        }
    }
    return false;
}

static int node_count(void)
{
    static nodes_info_t ni[NODES_MAX];
    return nodes_list(ni, NODES_MAX);
}

// Order: overview, network, time, sensors..., nodes..., [KNX], system
static int page_count(void)
{
    sensor_info_t si[SENSORS_MAX];
    return PAGE_FIXED_COUNT + sensors_list(si, SENSORS_MAX) + node_count() + (knx_page() ? 1 : 0);
}

// --- LVGL objects ---

static lv_obj_t *s_overview, *s_detail;
static lv_obj_t *s_clock, *s_date, *s_ntp;
static lv_obj_t *s_tile_cap[6], *s_tile_val[6];
static lv_obj_t *s_uptime, *s_warn, *s_pageno;
static lv_obj_t *s_ow_cap[OW_MAX_DEVICES], *s_ow_val[OW_MAX_DEVICES];
static lv_obj_t *s_overlay, *s_ovl_text;
static lv_obj_t *s_title, *s_pageno2;
// detail pages: 2 table columns, each row with 3 labels: name, number, decimals + unit or string
static lv_obj_t *s_cell[2][UI_TABLE_ROWS][3];
static const int k_col_x[2] = {14, 410};
static const int k_col_end[2] = {402, EPD_WIDTH - 2};   // text is cut here
#define TABLE_Y 40


static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *font, int x, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_black(), 0);
    lv_obj_set_pos(l, x, y);
    lv_label_set_text(l, "");
    return l;
}

static void set_text(lv_obj_t *l, const char *txt)
{
    // avoid invalidating (and refreshing the panel) when nothing changed
    if (strcmp(lv_label_get_text(l), txt) != 0) {
        lv_label_set_text(l, txt);
    }
}

static lv_obj_t *mk_container(lv_obj_t *scr)
{
    lv_obj_t *c = lv_obj_create(scr);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, EPD_WIDTH, EPD_HEIGHT);
    lv_obj_set_pos(c, 0, 0);
    return c;
}

static void build_screen(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    // overview
    s_overview = mk_container(scr);
    s_clock = mk_label(s_overview, &font_dejavu_bold_72, 10, 0);
    s_date = mk_label(s_overview, &font_dejavu_bold_24, 14, 86);
    s_ntp = mk_label(s_overview, &font_dejavu_14, 14, 120);
    for (int i = 0; i < 6; i++) {
        int x = 330 + (i % 2) * 235;
        int y = 2 + (i / 2) * 52;
        s_tile_cap[i] = mk_label(s_overview, &font_dejavu_14, x, y);
        s_tile_val[i] = mk_label(s_overview, &font_dejavu_bold_32, x, y + 14);
    }
    lv_obj_t *rule = lv_obj_create(s_overview);
    lv_obj_remove_style_all(rule);
    lv_obj_set_size(rule, EPD_WIDTH - 20, 2);
    lv_obj_set_pos(rule, 10, 160);
    lv_obj_set_style_bg_color(rule, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
    s_uptime = mk_label(s_overview, &font_dejavu_14, 14, 140);
    s_warn = mk_label(s_overview, &font_dejavu_14, 14, 165);
    lv_obj_set_width(s_warn, 715);
    lv_label_set_long_mode(s_warn, LV_LABEL_LONG_MODE_CLIP);
    s_pageno = mk_label(s_overview, &font_dejavu_14, 740, 165);
    for (int i = 0; i < OW_MAX_DEVICES; i++) {
        int x = 14 + (i % 4) * 195;
        int y = 186 + (i / 4) * 43;
        s_ow_cap[i] = mk_label(s_overview, &font_dejavu_14, x, y);
        s_ow_val[i] = mk_label(s_overview, &font_dejavu_bold_24, x, y + 14);
    }

    // detail pages: title + two table columns
    s_detail = mk_container(scr);
    s_title = mk_label(s_detail, &font_dejavu_bold_24, 14, 4);
    int row_h = lv_font_get_line_height(&font_dejavu_18);
    for (int c = 0; c < 2; c++) {
        for (int r = 0; r < UI_TABLE_ROWS; r++) {
            for (int k = 0; k < 3; k++) {
                s_cell[c][r][k] = mk_label(s_detail, &font_dejavu_18, k_col_x[c], TABLE_Y + r * row_h);
            }
            // the last cell can be long: cut at the column border, no line break
            lv_label_set_long_mode(s_cell[c][r][2], LV_LABEL_LONG_MODE_CLIP);
        }
    }
    s_pageno2 = mk_label(s_detail, &font_dejavu_14, 0, 0);   // top right: row 10 reaches y = 260
    lv_obj_align(s_pageno2, LV_ALIGN_TOP_RIGHT, -14, 10);     // keeps the right edge for "5/9 (2/3)"
    lv_obj_set_hidden(s_detail, true);

    // network-down overlay, above both pages
    s_overlay = lv_obj_create(scr);
    lv_obj_remove_style_all(s_overlay);
    lv_obj_set_size(s_overlay, 560, 96);
    lv_obj_set_pos(s_overlay, (EPD_WIDTH - 560) / 2, (EPD_HEIGHT - 96) / 2);
    lv_obj_set_style_bg_color(s_overlay, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_overlay, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_overlay, 4, 0);
    lv_obj_t *t = mk_label(s_overlay, &font_dejavu_bold_24, 16, 8);
    lv_label_set_text(t, "NETWORK DOWN");
    s_ovl_text = mk_label(s_overlay, &font_dejavu_18, 16, 40);
    lv_obj_set_hidden(s_overlay, true);
}

// --- formatting helpers ---

// value of a sensor that measures the room air (not a by-product such as the SCD4x temperature)
static void fmt_metric(char *buf, size_t len, const char *quantity, const char *fmt)
{
    metric_t m;
    if (metrics_get_ambient(quantity, &m)) {
        snprintf(buf, len, fmt, metrics_display_value(&m));   // mean over the display interval
    } else {
        strlcpy(buf, "--", len);
    }
}

static void fmt_time(char *buf, size_t len, const char *fmt, time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, len, fmt, &tm);
}

#define APPEND(buf, ...) snprintf((buf) + strlen(buf), sizeof(buf) - strlen(buf), __VA_ARGS__)

// --- pages ---

static void page_overview(int page, int count)
{
    char b[96];
    timesync_status_t t;
    timesync_get_status(&t);
    time_t now = time(NULL);

    if (t.synced) {
        fmt_time(b, sizeof(b), "%H:%M", now);
        set_text(s_clock, b);
        // no ISO offset here: it runs into the pressure tile (time page shows it)
        fmt_time(b, sizeof(b), "%a %Y-%m-%d  %Z", now);
        set_text(s_date, b);
        char last[16];
        fmt_time(last, sizeof(last), "%H:%M", t.last_sync);
        snprintf(b, sizeof(b), "NTP %s (%s), synced %s", t.server[0][0] ? t.server[0] : "-",
                 timesync_source_name(t.source), last);
    } else {
        set_text(s_clock, "--:--");
        set_text(s_date, "time not set");
        snprintf(b, sizeof(b), "NTP not synced yet (%s)", timesync_source_name(t.source));
    }
    set_text(s_ntp, b);

    // tiles: value from the best sensor for the quantity, with fallbacks
    metric_t m;
    // 0 temperature, 1 humidity, 2 pressure
    set_text(s_tile_cap[0], "Temperature");
    fmt_metric(b, sizeof(b), "temperature_c", "%.1f \xc2\xb0" "C");
    set_text(s_tile_val[0], b);
    set_text(s_tile_cap[1], "Humidity");
    fmt_metric(b, sizeof(b), "humidity_pct", "%.0f %%");
    set_text(s_tile_val[1], b);
    set_text(s_tile_cap[2], "Pressure");
    fmt_metric(b, sizeof(b), "pressure_hpa", "%.0f hPa");
    set_text(s_tile_val[2], b);
    // 3 air quality: BSEC IAQ, else raw gas resistance
    if (metrics_get_primary("iaq", &m)) {
        metric_t acc;
        bool has_acc = metrics_get_primary("iaq_accuracy", &acc);
        snprintf(b, sizeof(b), "IAQ (accuracy %.0f of 3)", has_acc ? acc.value : 0.0f);
        set_text(s_tile_cap[3], b);
        snprintf(b, sizeof(b), "%.0f", metrics_display_value(&m));
    } else if (metrics_get_primary("gas_ohm", &m)) {
        set_text(s_tile_cap[3], "Gas resistance (no IAQ)");
        snprintf(b, sizeof(b), "%.0f kOhm", metrics_display_value(&m) / 1000.0f);
    } else {
        set_text(s_tile_cap[3], "IAQ");
        strlcpy(b, "--", sizeof(b));
    }
    set_text(s_tile_val[3], b);
    // 4 CO2: measured (SCD4x); the BSEC estimate only if there is no SCD4x at all. With an SCD4x
    // the tile shows "--" from the first implausible reading and the value again only after
    // CO2_BACK_STREAK plausible readings in a row, so the caption does not flip every few seconds.
    scd4x_co2_state_t cs;
    bool have_scd = sensors_scd4x_co2_state(&cs);
    if (have_scd) {
        // any fault since the last update counts, also one the minute snapshot would miss
        if (cs.faults != s_co2_faults_seen) {
            s_co2_faults_seen = cs.faults;
            s_co2_from_scd = false;
        } else if (!s_co2_from_scd && cs.good_streak >= CO2_BACK_STREAK) {
            s_co2_from_scd = true;
        }
    }
    if (have_scd && s_co2_from_scd) {
        int days;
        if (sensors_scd4x_calibration_age(&days)) {
            snprintf(b, sizeof(b), "CO2 (calibrated %d d ago)", days);
        } else {
            strlcpy(b, "CO2 (not calibrated)", sizeof(b));
        }
        set_text(s_tile_cap[4], b);
        if (metrics_get_primary("co2_ppm", &m)) {
            snprintf(b, sizeof(b), "%.0f ppm", metrics_display_value(&m));
        } else {
            strlcpy(b, "--", sizeof(b));
        }
    } else if (have_scd) {
        // SCD41 present but faulty: "--", not the BSEC estimate (2200 ppm seen indoors)
        set_text(s_tile_cap[4], "CO2 (SCD41 fault)");
        strlcpy(b, "--", sizeof(b));
    } else if (metrics_get_primary("co2eq_ppm", &m)) {
        // no SCD41 at all: the BSEC estimate, marked as such (Thomas, 2026-11-17)
        set_text(s_tile_cap[4], "CO2 eq. (BSEC est.)");
        snprintf(b, sizeof(b), "%.0f ppm", metrics_display_value(&m));
    } else {
        set_text(s_tile_cap[4], "CO2");
        strlcpy(b, "--", sizeof(b));
    }
    set_text(s_tile_val[4], b);
    set_text(s_tile_cap[5], "Light");
    fmt_metric(b, sizeof(b), "illuminance_lx", "%.0f lx");
    set_text(s_tile_val[5], b);

    char up[24];
    console_fmt_uptime(up, sizeof(up), esp_timer_get_time(), false);
    snprintf(b, sizeof(b), "Uptime %s", up);
    set_text(s_uptime, b);

    // alert line: sensor limits, fresh-air hint, calibration progress
    char w[160], nw[120];
    sensors_warnings(w, sizeof(w));
    nodes_warnings(nw, sizeof(nw));
    if (nw[0]) {
        size_t l = strlen(w);
        snprintf(w + l, sizeof(w) - l, "%s%s", l ? "; " : "", nw);
    }
    if (w[0]) {
        char a[sizeof(w) + 4];
        snprintf(a, sizeof(a), "! %s", w);
        set_text(s_warn, a);
    } else {
        set_text(s_warn, "");
    }

    // 1-Wire probes: up to OW_MAX_DEVICES tiles, 4 per row
    sensors_ow_dev_t ow[OW_MAX_DEVICES];
    int found = 0;
    int n_ow = sensors_onewire_list(ow, OW_MAX_DEVICES, &found);
    for (int i = 0; i < OW_MAX_DEVICES; i++) {
        if (i < n_ow) {
            set_text(s_ow_cap[i], ow[i].name);
            if (ow_family(ow[i].rom) != OW_FAMILY_DS18B20) {
                strlcpy(b, "?", sizeof(b));
            } else if (ow[i].valid) {
                snprintf(b, sizeof(b), "%.1f \xc2\xb0" "C", ow[i].temp_c);
            } else {
                strlcpy(b, "--", sizeof(b));
            }
            set_text(s_ow_val[i], b);
        } else {
            set_text(s_ow_cap[i], "");
            set_text(s_ow_val[i], "");
        }
    }
    snprintf(b, sizeof(b), "%d/%d", page + 1, count);
    set_text(s_pageno, b);
}

// Network-down overlay on every page except the network page. Shown once the network has
// been down (no WLAN or no IPv4) for NET_DOWN_GRACE_US, so a normal boot does not flash it.
#define NET_DOWN_GRACE_US (20LL * 1000 * 1000)
static int64_t s_net_down_since = 1;   // 1 = "since boot"

static void update_overlay(void)
{
    netmgr_status_t n;
    netmgr_get_status(&n);
    int64_t now = esp_timer_get_time();
    bool up = n.associated && n.has_ip4;
    if (up) {
        s_net_down_since = 0;
    } else if (s_net_down_since == 0) {
        s_net_down_since = now;
    }
    bool show = !up && s_page != PAGE_NETWORK && now - s_net_down_since > NET_DOWN_GRACE_US;
    if (show) {
        char b[96];
        if (!n.ssid[0]) {
            strlcpy(b, "WLAN not configured - 'set wifi' on the console", sizeof(b));
        } else if (!n.associated) {
            snprintf(b, sizeof(b), "WLAN '%s' not connected", n.ssid);
        } else {
            snprintf(b, sizeof(b), "WLAN '%s' up, no IPv4 address (DHCP)", n.ssid);
        }
        char d[32];
        console_fmt_uptime(d, sizeof(d), now - s_net_down_since, false);
        char line[160];
        snprintf(line, sizeof(line), "%s\ndown for %s", b, d);
        set_text(s_ovl_text, line);
    }
    if (lv_obj_is_hidden(s_overlay) == show) {
        lv_obj_set_hidden(s_overlay, !show);
    }
}

// Detail pages: text in the table format of ui_table.h ("name\tnumber\tunit" = measured value,
// "name\ttext" = string, a line without a tab = text across the table column).
static void page_network(char *c0, size_t l0, char *c1, size_t l1)
{
    netmgr_status_t n;
    netmgr_get_status(&n);
    set_text(s_title, "Network");
    snprintf(c0, l0,
             "WLAN\t%s\nSSID\t%s\nRSSI\t%d\tdBm\nChannel\t%u\nBSSID\t" MACSTR "\nMAC\t" MACSTR
             "\nHostname\t%s\nReconnects\t%" PRIu32,
             n.associated ? "connected" : "NOT connected", n.ssid, n.associated ? n.rssi : 0, n.channel,
             MAC2STR(n.bssid), MAC2STR(n.mac), n.hostname, n.reconnects);
    c1[0] = '\0';
    if (n.has_ip4) {
        snprintf(c1, l1, "IPv4\t" IPSTR "\nMask\t" IPSTR "\nGateway\t" IPSTR "\nDNS\t" IPSTR "\n", IP2STR(&n.ip4.ip),
                 IP2STR(&n.ip4.netmask), IP2STR(&n.ip4.gw), IP2STR(&n.dns4[0]));
    } else {
        snprintf(c1, l1, "IPv4\t-\n");
    }
    // IPv6 addresses are too long for a value cell: text across the table column
    for (int i = 0; i < n.n_ip6 && i < 3; i++) {
        char a[48];
        netmgr_ip6_str(&n.ip6[i], a, sizeof(a));
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "%s\n", a);
    }
    if (n.has_ip6_ll) {
        char a[48];
        netmgr_ip6_str(&n.ip6_ll, a, sizeof(a));
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "%s (link-local)\n", a);
    }
    // configured host names: resolvable?
    netmgr_dns_result_t d[NETMGR_DNS_WATCH_MAX];
    int nd = netmgr_dns_results(d, NETMGR_DNS_WATCH_MAX);
    for (int i = 0; i < nd; i++) {
        snprintf(c0 + strlen(c0), l0 - strlen(c0), "\nDNS %s\t%s %s", d[i].label, d[i].name,
                 !d[i].checked ? "not checked yet" : (d[i].ok ? "ok" : "does NOT resolve"));
    }
}

static void page_time(char *c0, size_t l0, char *c1, size_t l1)
{
    timesync_status_t t;
    timesync_get_status(&t);
    set_text(s_title, "Time");
    time_t now = time(NULL);
    char d[40], last[40];
    fmt_time(d, sizeof(d), "%Y-%m-%d %H:%M %Z", now);
    char off[8];
    timesync_iso_offset(now, off, sizeof(off));
    strlcat(d, " ", sizeof(d));
    strlcat(d, off, sizeof(d));
    const char *tz = getenv("TZ");
    if (t.synced) {
        fmt_time(last, sizeof(last), "%Y-%m-%d %H:%M:%S", t.last_sync);
    } else {
        strlcpy(last, "never", sizeof(last));
    }
    snprintf(c0, l0, "Time\t%s\nTZ\t%s\nSynced\t%s\nLast\t%s\nSyncs\t%" PRIu32 "\nSource\t%s",
             t.synced ? d : "not set", tz ? tz : "-", t.synced ? "yes" : "no", last, t.sync_count,
             timesync_source_name(t.source));
    c1[0] = '\0';
    for (int i = 0; i < TIMESYNC_SLOTS; i++) {
        if (t.server[i][0]) {
            snprintf(c1 + strlen(c1), l1 - strlen(c1), "Server %d\t%s\n  reach\t0x%02x\n", i, t.server[i], t.reach[i]);
        }
    }
    snprintf(c1 + strlen(c1), l1 - strlen(c1), "Fallback\t%s", TIMESYNC_FALLBACK);
}

typedef struct {
    const char *prefix;
    char *buf;
    size_t len;
    int n;
} metric_list_t;

// one row "name\tnumber\tunit" for a metric; the rows flow into the table columns
static void add_metric_row(metric_list_t *ml, const char *quantity, const metric_t *m)
{
    char name[METRIC_KEY_LEN], num[24];
    const char *unit;
    bool value = ui_metric_format(quantity, m->value, m->state, name, sizeof(name), num, sizeof(num), &unit);
    char *b = ml->buf;
    const char *old = metrics_is_fresh(m) ? "" : " (old)";
    if (value) {
        snprintf(b + strlen(b), ml->len - strlen(b), "%s\t%s\t%s%s\n", name, num, unit, unit[0] ? old : old + 1);
    } else {
        snprintf(b + strlen(b), ml->len - strlen(b), "%s\t%s%s\n", name, num, old);
    }
    ml->n++;
}

static void add_metric(const metric_t *m, void *arg)
{
    metric_list_t *ml = arg;
    size_t pl = strlen(ml->prefix);
    if (strncmp(m->key, ml->prefix, pl) != 0 || m->key[pl] != '.') {
        return;
    }
    add_metric_row(ml, m->key + pl + 1, m);
}

static void page_sensor(int idx, char *c0, size_t l0, char *c1, size_t l1)
{
    sensor_info_t si[SENSORS_MAX];
    int n = sensors_list(si, SENSORS_MAX);
    if (idx >= n) {
        set_text(s_title, "Sensor");
        strlcpy(c0, "gone", l0);
        c1[0] = '\0';
        return;
    }
    const sensor_info_t *s = &si[idx];
    char t[64];
    snprintf(t, sizeof(t), "%s at %d:0x%02x%s", s->model, s->bus + 1, s->addr, s->supported ? "" : " - not supported");
    set_text(s_title, t);
    c0[0] = c1[0] = '\0';
    if (!s->supported) {
        snprintf(c0, l0, "%s\n\nDetected by its chip ID, but this firmware\nhas no driver for it yet.", s->info);
        return;
    }
    if (sensors_detail(idx, c0, l0)) {
        // a form feed splits the detail text: left and right table column
        char *ff = strchr(c0, '\f');
        if (ff) {
            *ff = '\0';
            strlcpy(c1, ff + 1, l1);
            return;
        }
        snprintf(c1, l1, "%s\nReads ok\t%" PRIu32 "\nErrors\t%" PRIu32, s->info, s->ok_count, s->err_count);
        return;
    }
    // metrics first (they flow into the next table columns), then the driver state
    metric_list_t ml = {.prefix = s->name, .buf = c0, .len = l0};
    metrics_foreach(add_metric, &ml);
    snprintf(c1 + strlen(c1), l1 - strlen(c1), "%s%s\nReads ok\t%" PRIu32 "\nErrors\t%" PRIu32, c1[0] ? "\n" : "",
             s->info, s->ok_count, s->err_count);
}

// metrics of a node: "<name>.x" and "<name>_<sensor>.x"
static void add_node_metric(const metric_t *m, void *arg)
{
    metric_list_t *ml = arg;
    size_t pl = strlen(ml->prefix);
    if (strncmp(m->key, ml->prefix, pl) != 0 || (m->key[pl] != '.' && m->key[pl] != '_')) {
        return;
    }
    const char *q = m->key + pl + 1;
    // "_" only with the sensor suffixes of protocol/README.md: not a node "balkon_2" on "balkon"
    if (m->key[pl] == '_' && strncmp(q, "bme280.", 7) && strncmp(q, "bme680.", 7) && strncmp(q, "bme690.", 7) &&
        strncmp(q, "ow", 2)) {
        return;
    }
    if (!strcmp(q, "counter") || !strcmp(q, "rssi_dbm") || !strcmp(q, "uptime_s") || !strcmp(q, "reset_reason") ||
        !strcmp(q, "display_full") || !strcmp(q, "display_partial") || !strcmp(q, "nvm_writes")) {
        return;   // node state: after the measured values (page_node)
    }
    add_metric_row(ml, q, m);
}

static void page_node(int idx, char *c0, size_t l0, char *c1, size_t l1)
{
    static nodes_info_t ni[NODES_MAX];
    int n = nodes_list(ni, NODES_MAX);
    if (idx >= n) {
        set_text(s_title, "Node");
        strlcpy(c0, "gone", l0);
        return;
    }
    const nodes_info_t *in = &ni[idx];
    char t[48], a[18];
    nodes_addr_format(in->addr, a, sizeof(a));
    snprintf(t, sizeof(t), "Node %s", in->name);
    set_text(s_title, t);
    metric_list_t ml = {.prefix = in->name, .buf = c0, .len = l0};
    metrics_foreach(add_node_metric, &ml);
    if (ml.n == 0) {
        strlcpy(c0, "no values yet", l0);
    }
    const char *st = in->level == NODES_ALARM ? "ALARM: no data" : (in->level == NODES_WARN ? "warning: no data" : "ok");
    char age[24] = "never", rssi[16] = "RSSI\t-";
    if (in->seen) {
        console_fmt_uptime(age, sizeof(age), esp_timer_get_time() - in->last_us, false);
        strlcat(age, " ago", sizeof(age));
        snprintf(rssi, sizeof(rssi), "RSSI\t%d\tdBm", in->rssi);
    }
    snprintf(c1 + strlen(c1), l1 - strlen(c1),
             "Address\t%s\nState\t%s\nLast\t%s\n%s\nCounter\t%lu\nReceived\t%lu\nLost\t%lu\n"
             "MIC errors\t%lu\nOld\t%lu\n",
             a, st, age, rssi, (unsigned long)in->counter, (unsigned long)in->rx, (unsigned long)in->missed,
             (unsigned long)in->mic_errors, (unsigned long)in->old);
    // node status and wear counters (protocol/README.md): only if the node sends them
    char key[METRIC_KEY_LEN];
    metric_t m;
    snprintf(key, sizeof(key), "%s.uptime_s", in->name);
    if (metrics_get(key, &m)) {
        char up[24];
        console_fmt_uptime(up, sizeof(up), (int64_t)m.value * 1000000, false);
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "Uptime\t%s%s\n", up, metrics_is_fresh(&m) ? "" : " (old)");
    }
    snprintf(key, sizeof(key), "%s.reset_reason", in->name);
    if (metrics_get(key, &m)) {
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "Reset\t%s\n", rk_reset_cause_text((int)m.value));
    }
    static const char *const wear[][2] = {{"display_full", "Display full"},
                                          {"display_partial", "Display partial"},
                                          {"nvm_writes", "NVM writes"}};
    for (size_t i = 0; i < sizeof(wear) / sizeof(wear[0]); i++) {
        snprintf(key, sizeof(key), "%s.%s", in->name, wear[i][0]);
        if (metrics_get(key, &m)) {
            snprintf(c1 + strlen(c1), l1 - strlen(c1), "%s\t%.0f\n", wear[i][1], (double)m.value);
        }
    }
}

static void life_load(void)
{
    nvs_handle_t h;
    size_t n = sizeof(s_life);
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "epd_life", s_life, &n) != ESP_OK || n != sizeof(s_life)) {
            memset(s_life, 0, sizeof(s_life));
        }
        nvs_close(h);
    }
    s_life_saved_us = esp_timer_get_time();
}

// lifetime counts = saved counts + counts since the start
static void life_counts(uint32_t *full, uint32_t *partial)
{
    epd_stats_t e;
    epd_get_stats(&e);
    *full = s_life[0] + e.full_count;
    *partial = s_life[1] + e.partial_count;
}

static void life_publish_and_save(void)
{
    uint32_t v[2];
    life_counts(&v[0], &v[1]);
    metrics_publish_state("hub.display_full", v[0]);
    metrics_publish_state("hub.display_partial", v[1]);
    if (esp_timer_get_time() - s_life_saved_us < LIFE_SAVE_US) {
        return;
    }
    s_life_saved_us = esp_timer_get_time();
    nvs_handle_t h;
    esp_err_t err = nvs_open("ui", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "epd_life", v, sizeof(v));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "event=epd_life_save_failed err=%s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "event=epd_life_saved full=%" PRIu32 " partial=%" PRIu32, v[0], v[1]);
    }
}

static void page_system(char *c0, size_t l0, char *c1, size_t l1)
{
    set_text(s_title, "System");
    const esp_app_desc_t *app = esp_app_get_description();
    char up[24];
    console_fmt_uptime(up, sizeof(up), esp_timer_get_time(), false);
    const char *rr;
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: rr = "power-on"; break;
    case ESP_RST_SW: rr = "software"; break;
    case ESP_RST_PANIC: rr = "panic"; break;
    case ESP_RST_TASK_WDT: rr = "task watchdog"; break;
    case ESP_RST_INT_WDT: rr = "interrupt watchdog"; break;
    case ESP_RST_BROWNOUT: rr = "brownout"; break;
    case ESP_RST_EXT: rr = "external"; break;
    default: rr = "other"; break;
    }
    snprintf(c0, l0, "Firmware\t%s\nIDF\t%s\nBoard\t%s\nUptime\t%s\nReset\t%s\nHeap free\t%u\tkB\nPSRAM free\t%u\tkB",
             app->version, app->idf_ver, BOARD_NAME, up, rr,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    c1[0] = '\0';
    for (int b = 0; b < BOARD_I2C_BUSES; b++) {
        int sda, scl;
        gpio_num_t psda, pscl;
        board_i2c_pins(b, &psda, &pscl);
        board_i2c_idle_levels(b, &sda, &scl);
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "I2C %d\tGPIO%d/%d, pull-ups %s\n", b + 1, psda, pscl,
                 (sda && scl) ? "ok" : "none");
    }
    epd_stats_t e;
    epd_get_stats(&e);
    uint32_t lf, lp;
    life_counts(&lf, &lp);
    snprintf(c1 + strlen(c1), l1 - strlen(c1),
             "E-paper\t%" PRIu32 " full, %" PRIu32 " partial\nE-paper life\t%" PRIu32 " full, %" PRIu32
             " partial\nLast SPI\t%" PRIu32 "\tms\nLast panel\t%" PRIu32 "\tms\nTimeouts\t%" PRIu32,
             e.full_count, e.partial_count, lf, lp, e.last_spi_ms, e.last_refresh_ms, e.busy_timeouts);
    uint32_t er;
    int pg;
    if (appcfg_nvs_erases(&er, &pg)) {
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "\nNVS erases\t%" PRIu32 " (%" PRIu32 " per sector)", er,
                 pg > 0 ? er / (uint32_t)pg : 0);
    }
    char token[HEALTH_TOKEN_LEN + 1];
    if (health_coredump_token(token, sizeof(token))) {
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "\nCore dump\tHTTP port 80\nToken\t%s", token);
    }
    char w[96];
    sensors_warnings(w, sizeof(w));
    if (w[0]) {
        snprintf(c1 + strlen(c1), l1 - strlen(c1), "\nWARNING %s", w);
    }
}

// KNX page: received values of the "listen" group addresses (not sent anywhere else).
static void page_knx(char *c0, size_t l0, char *c1, size_t l1)
{
    set_text(s_title, "KNX");
    static knx_ga_info_t g[KNX_GA_MAX];
    int n = knx_ga_list(g, KNX_GA_MAX);
    int64_t now = esp_timer_get_time();
    int shown = 0;
    for (int i = 0; i < n; i++) {
        if (g[i].dir != KNX_LISTEN) {
            continue;
        }
        char *c = shown < UI_TABLE_ROWS ? c0 : c1;
        size_t l = shown < UI_TABLE_ROWS ? l0 : l1;
        char name[24], val[16] = "--";
        const char *unit = "";
        if (g[i].name[0]) {
            strlcpy(name, g[i].name, sizeof(name));
        } else {
            knx_ga_format(g[i].ga, name, sizeof(name));
        }
        if (g[i].has_value) {
            snprintf(val, sizeof(val), "%.1f", knx_display_value(g[i].dpt, g[i].value));
            unit = knx_dpt_unit(g[i].dpt);
        }
        char age[16] = "";
        if (g[i].last_rx_us) {
            long long m = (now - g[i].last_rx_us) / 60000000;
            if (m < 1) {
                strlcpy(age, "<1 min", sizeof(age));
            } else if (m < 120) {
                snprintf(age, sizeof(age), "%lld min", m);
            } else {
                snprintf(age, sizeof(age), "%lld h", m / 60);
            }
        }
        snprintf(c + strlen(c), l - strlen(c), "%s\t%s\t%s%s%s\n", name, val, unit, unit[0] && age[0] ? ", " : "",
                 age);
        shown++;
    }
    knx_status_t k;
    knx_get_status(&k);
    snprintf(c1 + strlen(c1), l1 - strlen(c1), "%sBus\t%lu\ttelegrams/min\n%s", c1[0] ? "\n" : "",
             (unsigned long)k.rx_last_min, k.running ? "" : "KNX\tnot joined\n");
}

static void update_overlay(void);

// --- tables of the detail pages (docs/plan.md, "Detail pages as tables") ---

// UTF-8 code point at s[*i]; *i goes to the next one
static uint32_t utf8_next(const char *s, size_t n, size_t *i)
{
    unsigned char c = (unsigned char)s[*i];
    int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    uint32_t cp = len == 1 ? c : len == 2 ? (c & 0x1f) : len == 3 ? (c & 0x0f) : (c & 0x07);
    for (int k = 1; k < len && *i + k < n; k++) {
        cp = (cp << 6) | ((unsigned char)s[*i + k] & 0x3f);
    }
    *i += len;
    return cp;
}

static int text_width(const char *s, size_t n, void *ctx)
{
    const lv_font_t *f = ctx;
    int w = 0;
    size_t i = 0;
    while (i < n) {
        uint32_t cp = utf8_next(s, n, &i);
        size_t j = i;
        uint32_t next = i < n ? utf8_next(s, n, &j) : 0;
        w += lv_font_get_glyph_width(f, cp, next);
    }
    return w;
}

static void set_cell(lv_obj_t *l, int x, int y, const char *p, size_t n, int w)
{
    if (w > 0 && lv_obj_get_style_width(l, 0) != w) {
        lv_obj_set_width(l, w);
    }
    char b[96];
    snprintf(b, sizeof(b), "%.*s", (int)n, p);
    set_text(l, b);
    if (lv_obj_get_x_aligned(l) != x || lv_obj_get_y_aligned(l) != y) {
        lv_obj_set_pos(l, x, y);
    }
}

static void show_table(int c, const ui_col_t *col)
{
    static ui_row_t rows[UI_TABLE_ROWS];
    int n = col ? ui_table_layout(col->text, col->len, rows, UI_TABLE_ROWS, text_width, (void *)&font_dejavu_18) : 0;
    if (col && col->more && n == UI_TABLE_ROWS) {
        // more rows than the sub-pages can show: the last row tells it
        memset(&rows[n - 1], 0, sizeof(rows[0]));
        rows[n - 1].kind = UI_ROW_SPAN;
        rows[n - 1].text = "...";
        rows[n - 1].text_len = 3;
    }
    int x0 = k_col_x[c], row_h = lv_font_get_line_height(&font_dejavu_18);
    for (int r = 0; r < UI_TABLE_ROWS; r++) {
        lv_obj_t **cell = s_cell[c][r];
        int y = TABLE_Y + r * row_h;
        const ui_row_t *w = &rows[r];
        if (r >= n) {
            set_text(cell[0], "");
            set_text(cell[1], "");
            set_text(cell[2], "");
            continue;
        }
        set_cell(cell[0], x0, y, w->name ? w->name : "", w->name_len, 0);
        if (w->kind == UI_ROW_VALUE) {
            set_cell(cell[1], x0 + w->x_num, y, w->num, w->num_len, 0);
            char v[96];
            // decimals, then the unit with one space (no space without a unit)
            snprintf(v, sizeof(v), "%.*s%s%.*s", (int)w->frac_len, w->frac, w->text_len ? " " : "",
                     (int)w->text_len, w->text);
            set_cell(cell[2], x0 + w->x_val, y, v, strlen(v), k_col_end[c] - x0 - w->x_val);
        } else {
            set_text(cell[1], "");
            set_cell(cell[2], x0 + w->x_val, y, w->text, w->text_len, k_col_end[c] - x0 - w->x_val);
        }
    }
}

static void update_page(void)
{
    update_overlay();
    int count = page_count();
    if (s_page >= count) {
        s_page = 0;
    }
    bool ov = s_page == PAGE_OVERVIEW;
    if (ov) {
        lv_obj_set_hidden(s_detail, true);
        lv_obj_set_hidden(s_overview, false);
        page_overview(s_page, count);
        return;
    }
    lv_obj_set_hidden(s_overview, true);
    lv_obj_set_hidden(s_detail, false);

    // 5 KB: PSRAM, the internal RAM is short (hub/CLAUDE.md "Big buffers")
    EXT_RAM_BSS_ATTR static char c0[1536], c1[1024], all[2600];
    c0[0] = c1[0] = '\0';
    if (s_page == PAGE_NETWORK) {
        page_network(c0, sizeof(c0), c1, sizeof(c1));
    } else if (s_page == PAGE_TIME) {
        page_time(c0, sizeof(c0), c1, sizeof(c1));
    } else if (s_page == count - 1) {
        page_system(c0, sizeof(c0), c1, sizeof(c1));
    } else if (s_page == count - 2 && knx_page()) {
        page_knx(c0, sizeof(c0), c1, sizeof(c1));
    } else {
        sensor_info_t si[SENSORS_MAX];
        int idx = s_page - PAGE_TIME - 1, ns = sensors_list(si, SENSORS_MAX);
        if (idx < ns) {
            page_sensor(idx, c0, sizeof(c0), c1, sizeof(c1));
        } else {
            page_node(idx - ns, c0, sizeof(c0), c1, sizeof(c1));
        }
    }
    // left text, then the right text: both flow into table columns of 10 rows, two per sub-page
    snprintf(all, sizeof(all), "%s\f%s", c0, c1);
    static ui_col_t cols[UI_TABLE_COLS_MAX];
    int nc = ui_table_columns(all, strlen(all), UI_TABLE_ROWS, cols, UI_TABLE_COLS_MAX);
    s_sub_count = nc > 2 ? (nc + 1) / 2 : 1;
    if (s_sub >= s_sub_count) {
        s_sub = 0;
    }
    show_table(0, 2 * s_sub < nc ? &cols[2 * s_sub] : NULL);
    show_table(1, 2 * s_sub + 1 < nc ? &cols[2 * s_sub + 1] : NULL);
    char b[64];
    if (s_sub_count > 1) {
        snprintf(b, sizeof(b), "%d/%d (%d/%d)", s_page + 1, count, s_sub + 1, s_sub_count);
    } else {
        snprintf(b, sizeof(b), "%d/%d", s_page + 1, count);
    }
    set_text(s_pageno2, b);
}

// --- LVGL glue ---

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    // I1 buffers start with an 8-byte palette (2 x lv_color32_t)
    memcpy(s_frame, px_map + 8, s_stride * EPD_HEIGHT);
    s_frame_new = true;
    lv_display_flush_ready(disp);
}

static void render_and_show(void)
{
    s_frame_new = false;
    lv_refr_now(s_disp);
    bool full = s_force_full || s_partials_since_full >= UI_FULL_EVERY;
    if (!s_frame_new && !full) {
        return;
    }
    if (!full && memcmp(s_frame, s_shown, s_stride * EPD_HEIGHT) == 0) {
        return;   // nothing visible changed
    }
    if (epd_show(s_frame, s_stride, full) == ESP_OK) {
        memcpy(s_shown, s_frame, s_stride * EPD_HEIGHT);
        s_partials_since_full = full ? 0 : s_partials_since_full + 1;
        s_force_full = false;
    }
}

// --- events ---

static void on_app_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    ui_msg_t m = {.type = MSG_REDRAW};
    if (id == APP_EVENT_KEY) {
        m.type = MSG_KEY;
        m.key = *(const app_key_event_t *)data;
    }
    xQueueSend(s_q, &m, 0);
}

static void handle_key(const app_key_event_t *k)
{
    int count = page_count();
    switch (k->key) {
    case APP_KEY_DOWN:
        s_page = (s_page + 1) % count;
        s_sub = 0;
        break;
    case APP_KEY_UP:
        s_page = (s_page + count - 1) % count;
        s_sub = 0;
        break;
    case APP_KEY_MENU:
        s_page = PAGE_OVERVIEW;
        s_sub = 0;
        break;
    case APP_KEY_EXIT:
        // the lower key: next sub-page of a detail page (docs/plan.md "Sub-pages")
        if (s_page != PAGE_OVERVIEW && s_sub_count > 1) {
            s_sub = (s_sub + 1) % s_sub_count;
        }
        break;
    case APP_KEY_OK:
        s_force_full = true;   // manual "clean the screen"
        break;
    case APP_KEY_BOOT:
        if (k->long_press) {
            sensors_scd4x_fresh_air_start();   // "I am in fresh air"
        }
        break;
    }
    ESP_LOGI(TAG, "event=key key=%d long=%d page=%d pages=%d sub=%d", k->key, k->long_press, s_page + 1, count,
             s_sub + 1);
}

// Display refresh: at every boundary of the display interval (60 s = start of each minute,
// aligned to UTC once NTP synced), REFRESH_AFTER_US after it - the clock has turned and the
// sensors without a cadence finished 100 ms before the boundary.
#define REFRESH_AFTER_US (20LL * 1000)
static int64_t s_last_boundary_us;

static int64_t next_boundary_us(void)
{
    appcfg_t c;
    appcfg_get(&c);
    int64_t b = sched_next_us(c.display_s, esp_timer_get_time() - REFRESH_AFTER_US);
    if (b <= s_last_boundary_us) {
        b = sched_next_us(c.display_s, s_last_boundary_us);   // woke a tick early: not this one again
    }
    return b;
}

static TickType_t ticks_until(int64_t t_us)
{
    int64_t us = t_us - esp_timer_get_time();
    if (us <= 0) {
        return 0;
    }
    int64_t tick_us = portTICK_PERIOD_MS * 1000LL;
    return (TickType_t)((us + tick_us - 1) / tick_us);   // rounded up: never before t_us
}

static void ui_task(void *arg)
{
    health_id_t hid = health_register("ui");
    life_load();
    update_page();
    render_and_show();
    life_publish_and_save();
    for (;;) {
        ui_msg_t m;
        int64_t boundary = next_boundary_us();
        health_alive(hid, boundary + REFRESH_AFTER_US - esp_timer_get_time());   // the wait below
        if (xQueueReceive(s_q, &m, ticks_until(boundary + REFRESH_AFTER_US)) != pdTRUE) {
            // interval boundary: the tiles show the means of the interval that just ended
            s_last_boundary_us = boundary;
            metrics_close_window(METRICS_WIN_DISPLAY);
        } else {
            if (m.type == MSG_KEY) {
                handle_key(&m.key);
            } else {
                // let a burst (associated, IPv4, IPv6, NTP) settle before refreshing the panel
                TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(UI_EVENT_SETTLE_MS);
                while (xQueueReceive(s_q, &m, until - xTaskGetTickCount()) == pdTRUE) {
                    if (m.type == MSG_KEY) {
                        handle_key(&m.key);
                        break;
                    }
                    if ((int32_t)(until - xTaskGetTickCount()) <= 0) {
                        break;
                    }
                }
            }
        }
        update_page();
        render_and_show();
        life_publish_and_save();
    }
}

// "screen [scale]": the frame last sent to the panel as ASCII art, one char per scale x scale
// pixels ('#' = any black pixel). Lets you check the layout without looking at the panel.
static int cmd_screen(int argc, char **argv)
{
    // "screen key up|down|exit|menu": the same as the key on the board (page test without the board)
    if (argc == 3 && strcmp(argv[1], "key") == 0) {
        ui_msg_t m = {.type = MSG_KEY};
        if (strcmp(argv[2], "up") == 0) {
            m.key.key = APP_KEY_UP;
        } else if (strcmp(argv[2], "down") == 0) {
            m.key.key = APP_KEY_DOWN;
        } else if (strcmp(argv[2], "exit") == 0) {
            m.key.key = APP_KEY_EXIT;
        } else if (strcmp(argv[2], "menu") == 0) {
            m.key.key = APP_KEY_MENU;
        } else {
            printf("usage: screen key up|down|exit|menu\n");
            return 1;
        }
        xQueueSend(s_q, &m, 0);
        return 0;
    }
    int sc = argc > 1 ? atoi(argv[1]) : 4;
    if (sc < 1 || sc > 16) {
        sc = 4;
    }
    for (int y = 0; y < EPD_HEIGHT; y += sc) {
        char line[EPD_WIDTH + 2];
        int n = 0;
        for (int x = 0; x < EPD_WIDTH; x += sc) {
            bool black = false;
            for (int dy = 0; dy < sc && y + dy < EPD_HEIGHT && !black; dy++) {
                for (int dx = 0; dx < sc && x + dx < EPD_WIDTH; dx++) {
                    int px = x + dx;
                    if (!(s_shown[(y + dy) * s_stride + px / 8] & (0x80 >> (px % 8)))) {
                        black = true;
                        break;
                    }
                }
            }
            line[n++] = black ? '#' : '.';
        }
        line[n] = '\0';
        printf("%s\n", line);
    }
    return 0;
}

static esp_err_t display_init(void)
{
    lv_init();
    lv_tick_set_cb(tick_ms);

    s_disp = lv_display_create(EPD_WIDTH, EPD_HEIGHT);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_I1);
    s_stride = lv_draw_buf_width_to_stride(EPD_WIDTH, LV_COLOR_FORMAT_I1);
    size_t buf_size = s_stride * EPD_HEIGHT + 8;
    void *buf = heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);
    s_frame = heap_caps_malloc(s_stride * EPD_HEIGHT, MALLOC_CAP_SPIRAM);
    s_shown = heap_caps_calloc(1, s_stride * EPD_HEIGHT, MALLOC_CAP_SPIRAM);
    if (!buf || !s_frame || !s_shown) {
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_buffers(s_disp, buf, NULL, buf_size, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    ESP_LOGI(TAG, "event=ready lvgl=%d.%d.%d width=%d height=%d format=I1 stride=%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH,
             EPD_WIDTH, EPD_HEIGHT, s_stride);
    const esp_console_cmd_t c = {.command = "screen", .help = "screen [scale]: print the panel content; screen key up|down|exit|menu: as the key", .func = cmd_screen};
    esp_console_cmd_register(&c);
    return ESP_OK;
}

esp_err_t ui_start(void)
{
    esp_err_t err = display_init();
    if (err != ESP_OK) {
        return err;
    }
    build_screen();

    s_q = xQueueCreate(8, sizeof(ui_msg_t));
    esp_event_handler_register(APP_EVENT, ESP_EVENT_ANY_ID, on_app_event, NULL);
    // LVGL rendering + 1 bpp blending: generous stack
    xTaskCreate(ui_task, "ui", 8192, NULL, 3, NULL);
    return ESP_OK;
}

// --- safe mode: one static screen, no UI task ---

// If the display code caused the crashes, it gets one chance to crash, not one each minute.
static void safe_task(void *arg)
{
    netmgr_status_t n;
    for (int i = 0; i < 30; i++) {   // wait for an address, so that the screen can show the URL
        netmgr_get_status(&n);
        if (n.has_ip4) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    health_status_t h;
    health_get_status(&h);
    char text[400];
    size_t o = snprintf(text, sizeof(text),
                        "The hub had %d crashes in less than %d minutes.\n"
                        "Sensors and display are off: the values are not updated.\n"
                        "Network, console, syslog and Carbon operate.\n"
                        "To start normally: command 'reboot' on the console.\n",
                        h.history_n, HEALTH_SAFE_WINDOW_S / 60);
    char token[HEALTH_TOKEN_LEN + 1];
    if (health_coredump_token(token, sizeof(token)) && o < sizeof(text)) {
        if (n.has_ip4) {
            snprintf(text + o, sizeof(text) - o, "Core dump: http://" IPSTR "/coredump?token=%s", IP2STR(&n.ip4.ip),
                     token);
        } else {
            snprintf(text + o, sizeof(text) - o, "Core dump: http://%s/coredump?token=%s", n.hostname, token);
        }
    }
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    // font_dejavu_bold_72 has digits only (tools/mkfont.py, DIGITS_ONLY)
    set_text(mk_label(scr, &font_dejavu_bold_32, 14, 10), "SAFE MODE");
    lv_obj_t *t = mk_label(scr, &font_dejavu_18, 14, 60);
    lv_obj_set_width(t, EPD_WIDTH - 28);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
    set_text(t, text);
    s_force_full = true;
    render_and_show();
    ESP_LOGW(TAG, "event=safe_mode_screen shown=1");
    vTaskDelete(NULL);
}

esp_err_t ui_start_safe_mode(void)
{
    esp_err_t err = display_init();
    if (err != ESP_OK) {
        return err;
    }
    return xTaskCreate(safe_task, "ui_safe", 8192, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
