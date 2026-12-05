// Sharp memory display: own framebuffer (src/fb.c) and display_write() of the ls0xx driver
// (README "Display"). The Zephyr character framebuffer (CFB) gave only random dots on this
// display (2026-12-05); its fonts are used here.
#include "display.h"

#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "fb.h"
#include "nodelogic.h"

// fonts of the Zephyr CFB (zephyr/subsys/fb/cfb_fonts.c, CONFIG_CHARACTER_FRAMEBUFFER_USE_DEFAULT_FONTS)
extern const uint8_t cfb_font_1016[95][20];
extern const uint8_t cfb_font_1524[95][45];
extern const uint8_t cfb_font_2032[95][80];
static const fb_font_t font_s = {&cfb_font_1016[0][0], 10, 16};
static const fb_font_t font_m = {&cfb_font_1524[0][0], 15, 24};
static const fb_font_t font_l = {&cfb_font_2032[0][0], 20, 32};

LOG_MODULE_REGISTER(disp, LOG_LEVEL_INF);

#define W DT_PROP(DT_CHOSEN(zephyr_display), width)
#define H DT_PROP(DT_CHOSEN(zephyr_display), height)
#define ROW 18   // 10x16 font plus 2 pixels

static const struct device *const dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
static K_MUTEX_DEFINE(lock);
static K_SEM_DEFINE(wake, 0, 1);
static disp_data_t data = {.batt_pct = -1};
static bool show_seconds;
static volatile bool hold;
static uint8_t fbuf[W / 8 * H];
static fb_t fb = {fbuf, W, H};

static void text(const fb_font_t *font, int x, int y, const char *str)
{
    fb_text(&fb, font, x, y, str);
}

// frame 33 x 16 with a contact on the right, 4 bars of 6 pixels inside
static void battery(int x, int y, int pct)
{
    fb_rect(&fb, x, y, x + 32, y + 15);
    fb_fill(&fb, x + 33, y + 4, x + 35, y + 11, true);
    for (int i = 0; i < nl_batt_bars(pct); i++) {
        fb_fill(&fb, x + 3 + i * 7, y + 3, x + 8 + i * 7, y + 12, true);
    }
    char str[12];
    snprintf(str, sizeof(str), "%d%%", pct);
    text(&font_s, x + 36 - (int)strlen(str) * 10, y + 18, str);
}

static void flush(void)
{
    struct display_buffer_descriptor d = {.buf_size = sizeof(fbuf), .width = W, .height = H, .pitch = W};
    int r = display_write(dev, 0, 0, &d, fbuf);
    if (r) {
        LOG_ERR("event=write_failed result=%d", r);
    }
}

static int64_t render(void)
{
    disp_data_t d;
    k_mutex_lock(&lock, K_FOREVER);
    d = data;
    k_mutex_unlock(&lock);

    char s[32];
    int64_t now_ms = k_uptime_get();
    nl_time_state_t ts = nl_time_state(d.synced, d.uptime_at_sync_ms / 1000, now_ms / 1000);
    uint32_t utc = nl_utc_now(d.utc_at_sync, d.uptime_at_sync_ms, now_ms);

    fb_clear(&fb);
    if (ts == NL_TIME_OK || ts == NL_TIME_NO_HUB) {
        struct tm tm;
        nl_local(utc, &d.tz, &tm);
        if (show_seconds) {
            snprintf(s, sizeof(s), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
            text(&font_m, 0, 4, s);
        } else {
            snprintf(s, sizeof(s), "%02d:%02d", tm.tm_hour, tm.tm_min);
            text(&font_l, 0, 0, s);
        }
        snprintf(s, sizeof(s), "%02d.%02d.%04d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
        text(&font_s, 0, 36, s);
    } else {
        text(&font_l, 0, 0, "--:--");
    }
    if (d.batt_pct >= 0) {
        battery(W - 37, 0, d.batt_pct);
    }
    int y = 36 + ROW;
    if (d.air_ok) {
        snprintf(s, sizeof(s), "%.1fC %.0f%%", (double)d.t, (double)d.rh);
        text(&font_s, 0, y, s);
        y += ROW;
    }
    if (d.p_ok) {
        snprintf(s, sizeof(s), "%.1f hPa", (double)d.p_hpa);
        text(&font_s, 0, y, s);
        y += ROW;
    }
    for (int i = 0; i < d.n_ow && i < DISP_OW_MAX; i++) {
        if (d.ow_ok[i]) {
            snprintf(s, sizeof(s), "%d: %.1fC", i + 1, (double)d.ow_t[i]);
        } else {
            snprintf(s, sizeof(s), "%d: --", i + 1);
        }
        text(&font_s, 0, y, s);
        y += ROW;
    }
    const char *st = d.two_hubs ? "2 hubs reply!" : ts == NL_TIME_NONE ? "no time yet"
                                                  : ts == NL_TIME_OK     ? NULL
                                                                         : "no hub";
    if (st) {
        text(&font_s, 0, H - 16, st);
    }
    flush();

    // next wake: the next second or minute boundary of the shown clock
    int64_t step = show_seconds ? 1000 : 60000;
    if (ts == NL_TIME_OK || ts == NL_TIME_NO_HUB) {
        return step - nl_utc_ms(d.utc_at_sync, d.uptime_at_sync_ms, now_ms) % step;
    }
    return step;
}

static void thread_fn(void *a, void *b, void *c)
{
    for (;;) {
        int64_t wait = hold ? 1000 : render();
        k_sem_take(&wake, K_MSEC(wait));
    }
}

K_THREAD_STACK_DEFINE(disp_stack, 3072);
static struct k_thread disp_thread;

int display_start(bool seconds)
{
    show_seconds = seconds;
    if (!device_is_ready(dev)) {
        LOG_ERR("event=not_ready");
        return -ENODEV;
    }
    k_thread_create(&disp_thread, disp_stack, K_THREAD_STACK_SIZEOF(disp_stack), thread_fn, NULL, NULL, NULL,
                    K_LOWEST_APPLICATION_THREAD_PRIO, 0, K_NO_WAIT);
    k_thread_name_set(&disp_thread, "display");
    LOG_INF("event=started seconds=%d", seconds);
    return 0;
}

void display_hold(bool h)
{
    hold = h;
    k_sem_give(&wake);
}

void display_set_seconds(bool seconds)
{
    show_seconds = seconds;
    k_sem_give(&wake);
}

void display_update(const disp_data_t *d)
{
    k_mutex_lock(&lock, K_FOREVER);
    data = *d;
    k_mutex_unlock(&lock);
    k_sem_give(&wake);
}
