// Sharp memory display through the Zephyr character framebuffer (README "Display").
#include "display.h"

#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/display/cfb.h>
#include <zephyr/drivers/display.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "nodelogic.h"

LOG_MODULE_REGISTER(disp, LOG_LEVEL_INF);

#define W 168
#define ROW 18   // 10x16 font plus 2 pixels

static const struct device *const dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
static K_MUTEX_DEFINE(lock);
static K_SEM_DEFINE(wake, 0, 1);
static disp_data_t data = {.batt_pct = -1};
static bool show_seconds;
static int font_s = -1, font_m = -1, font_l = -1;   // 10x16, 15x24, 20x32

static void text(int font, int x, int y, const char *s)
{
    cfb_framebuffer_set_font(dev, font);
    cfb_draw_text(dev, s, x, y);
}

static void hline(int x0, int x1, int y)
{
    struct cfb_position a = {x0, y}, b = {x1, y};
    cfb_draw_line(dev, &a, &b);
}

// frame 33 x 16 with a contact on the right, 4 bars of 6 pixels inside
static void battery(int x, int y, int pct)
{
    struct cfb_position a = {x, y}, b = {x + 32, y + 15};
    cfb_draw_rect(dev, &a, &b);
    struct cfb_position c = {x + 33, y + 4}, d = {x + 35, y + 11};
    cfb_draw_rect(dev, &c, &d);
    for (int i = 0; i < nl_batt_bars(pct); i++) {
        for (int yy = y + 3; yy <= y + 12; yy++) {
            hline(x + 3 + i * 7, x + 8 + i * 7, yy);
        }
    }
    char s[12];
    snprintf(s, sizeof(s), "%d%%", pct);
    text(font_s, x + 36 - (int)strlen(s) * 10, y + 18, s);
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

    cfb_framebuffer_clear(dev, false);
    if (ts == NL_TIME_OK || ts == NL_TIME_NO_HUB) {
        struct tm tm;
        nl_local(utc, &d.tz, &tm);
        if (show_seconds) {
            snprintf(s, sizeof(s), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
            text(font_m, 0, 4, s);
        } else {
            snprintf(s, sizeof(s), "%02d:%02d", tm.tm_hour, tm.tm_min);
            text(font_l, 0, 0, s);
        }
        snprintf(s, sizeof(s), "%02d.%02d.%04d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
        text(font_s, 0, 36, s);
    } else {
        text(font_l, 0, 0, "--:--");
    }
    if (d.batt_pct >= 0) {
        battery(W - 37, 0, d.batt_pct);
    }
    int y = 36 + ROW;
    if (d.air_ok) {
        snprintf(s, sizeof(s), "%.1fC %.0f%%", (double)d.t, (double)d.rh);
        text(font_s, 0, y, s);
        y += ROW;
    }
    if (d.p_ok) {
        snprintf(s, sizeof(s), "%.1f hPa", (double)d.p_hpa);
        text(font_s, 0, y, s);
        y += ROW;
    }
    for (int i = 0; i < d.n_ow && i < DISP_OW_MAX; i++) {
        if (d.ow_ok[i]) {
            snprintf(s, sizeof(s), "%d: %.1fC", i + 1, (double)d.ow_t[i]);
        } else {
            snprintf(s, sizeof(s), "%d: --", i + 1);
        }
        text(font_s, (i % 2) * 84, y, s);
        if (i % 2 || i == d.n_ow - 1) {
            y += ROW;
        }
    }
    const char *st = d.two_hubs ? "2 hubs reply!" : ts == NL_TIME_NONE ? "no time yet"
                                                  : ts == NL_TIME_OK     ? NULL
                                                                         : "no hub";
    if (st) {
        text(font_s, 0, 144 - 16, st);
    }
    cfb_framebuffer_finalize(dev);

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
        int64_t wait = render();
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
    display_set_pixel_format(dev, PIXEL_FORMAT_MONO01);
    int r = cfb_framebuffer_init(dev);
    if (r) {
        LOG_ERR("event=cfb_init_failed result=%d", r);
        return r;
    }
    // MONO01: 1 = white. cfb sets the drawn pixels to 1; inverted: black text on white
    cfb_framebuffer_invert(dev);
    for (int i = 0; i < cfb_get_numof_fonts(dev); i++) {
        uint8_t w, h;
        cfb_get_font_size(dev, i, &w, &h);
        font_s = (w == 10 && h == 16) ? i : font_s;
        font_m = (w == 15 && h == 24) ? i : font_m;
        font_l = (w == 20 && h == 32) ? i : font_l;
    }
    if (font_s < 0 || font_m < 0 || font_l < 0) {
        LOG_ERR("event=fonts_missing s=%d m=%d l=%d", font_s, font_m, font_l);
        return -ENOENT;
    }
    display_blanking_off(dev);
    k_thread_create(&disp_thread, disp_stack, K_THREAD_STACK_SIZEOF(disp_stack), thread_fn, NULL, NULL, NULL,
                    K_LOWEST_APPLICATION_THREAD_PRIO, 0, K_NO_WAIT);
    k_thread_name_set(&disp_thread, "display");
    LOG_INF("event=started seconds=%d", seconds);
    return 0;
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
