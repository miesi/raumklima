// Display of the node (README "Display"): own framebuffer (src/fb.c) and display_write().
// The format comes from display_get_capabilities(): Sharp ls0xx (rows, LSB left, 1 = white) or
// SSD16xx e-paper (8 pixels on top of each other in one byte, MSB = top, 1 = black). The
// Zephyr character framebuffer (CFB) gave only random dots on the Sharp display (2026-12-05);
// its fonts are used here.
#include "display.h"

#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/mipi_dbi.h>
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
#define ROW 18          // 10x16 font plus 2 pixels
#define FULL_EVERY 30   // e-paper: each 30th refresh is a full refresh (README "Display")

static const struct device *const dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
static K_MUTEX_DEFINE(lock);
static K_SEM_DEFINE(wake, 0, 1);
static disp_data_t data = {.batt_pct = -1};
static bool show_seconds;
static volatile bool hold;
static volatile int test_left;       // rk epdpartial: refreshes that are left
static bool epd;                     // e-paper: refresh only on a change, partial / full
static uint8_t fbuf[W * H / 8];
static uint8_t shown[W * H / 8];     // e-paper: the last written picture
static bool have_shown;
static int refreshes;                // e-paper: since the last full refresh
static uint32_t n_full, n_partial;
static int64_t last_full_ms = -1, last_partial_ms = -1;   // duration of the last refresh
static fb_t fb = {fbuf, W, H, FB_ROWS_LSB_WHITE1};

static void text(const fb_font_t *font, int x, int y, const char *str)
{
    fb_text(&fb, font, x, y, str);
}

// frame 33 x 16 with a contact on the right, 4 bars of 6 pixels inside; percent below it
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

#if DT_NODE_EXISTS(DT_NODELABEL(epd))
// Write the image into the RAM for the old image (0x26). The panel compares the two RAMs in a
// partial refresh. The driver of NCS v3.4.3 writes 0x26 only for a full refresh. The RAM window
// and the RAM pointer are as the driver set them (full image).
static int write_old_image(void)
{
    static const struct device *const mipi = DEVICE_DT_GET(DT_PARENT(DT_NODELABEL(epd)));
    static const struct mipi_dbi_config dbi = {
        .mode = MIPI_DBI_MODE_SPI_4WIRE,
        .config = MIPI_DBI_SPI_CONFIG_DT(DT_NODELABEL(epd), SPI_OP_MODE_MASTER | SPI_WORD_SET(8), 0),
    };
    int r = mipi_dbi_command_write(mipi, &dbi, 0x26, fbuf, sizeof(fbuf));
    mipi_dbi_release(mipi, &dbi);
    return r;
}
#else
static int write_old_image(void)
{
    return 0;
}
#endif

static void flush(void)
{
    struct display_buffer_descriptor d = {.buf_size = sizeof(fbuf), .width = W, .height = H, .pitch = W};
    if (!epd) {
        int r = display_write(dev, 0, 0, &d, fbuf);
        if (r) {
            LOG_ERR("event=write_failed result=%d", r);
        }
        return;
    }
    if (have_shown && memcmp(fbuf, shown, sizeof(fbuf)) == 0) {
        return;   // e-paper: no refresh without a change
    }
    bool full = !have_shown || refreshes >= FULL_EVERY;
    int64_t t0 = k_uptime_get();
    int r;
    if (full) {
        // ssd16xx: with blanking on, write only; blanking off does a full refresh
        display_blanking_on(dev);
        r = display_write(dev, 0, 0, &d, fbuf);
        int r2 = display_blanking_off(dev);
        r = r ? r : r2;
    } else {
        r = display_write(dev, 0, 0, &d, fbuf);   // partial refresh (profile "partial")
        if (r == 0) {
            r = write_old_image();
        }
    }
    if (r) {
        LOG_ERR("event=write_failed result=%d full=%d", r, full);
        return;
    }
    memcpy(shown, fbuf, sizeof(fbuf));
    have_shown = true;
    refreshes = full ? 0 : refreshes + 1;
    // full: only the time to write the image, because display_blanking_off() does not wait for
    // BUSY. Test of BUSY: rk epdtest
    if (full) {
        n_full++;
        last_full_ms = k_uptime_get() - t0;
    } else {
        n_partial++;
        last_partial_ms = k_uptime_get() - t0;
    }
    LOG_INF("event=refresh full=%d ms=%lld", full, k_uptime_get() - t0);
}

static int64_t render(void)
{
    disp_data_t d;
    k_mutex_lock(&lock, K_FOREVER);
    d = data;
    k_mutex_unlock(&lock);

    char s[32];
    int64_t now_ms = k_uptime_get();
    nl_time_state_t ts = nl_time_state(d.src, d.uptime_at_sync_ms / 1000, now_ms / 1000);
    bool have_time = ts == NL_TIME_OK || ts == NL_TIME_NO_HUB || ts == NL_TIME_RTC;
    uint32_t utc = nl_utc_now(d.utc_at_sync, d.uptime_at_sync_ms, now_ms);
    bool big = W >= 200;   // time 40x64 (font_l doubled) on the 200 x 200 e-paper
    bool seconds = show_seconds && !epd;

    fb_clear(&fb);
    int y;
    if (big) {
        // line 1: HH:MM over the full width; line 2: date left, battery right
        if (have_time) {
            struct tm tm;
            nl_local(utc, &d.tz, &tm);
            snprintf(s, sizeof(s), "%02d:%02d", tm.tm_hour, tm.tm_min);
            fb_text_scaled(&fb, &font_l, (W - 5 * 40) / 2, 0, s, 2);
            snprintf(s, sizeof(s), "%02d.%02d.%04d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
            text(&font_s, 0, 70, s);
        } else {
            fb_text_scaled(&fb, &font_l, (W - 5 * 40) / 2, 0, "--:--", 2);
        }
        if (d.batt_pct >= 0) {
            battery(W - 37, 66, d.batt_pct);
        }
        y = 104;
        if (d.air_ok) {
            snprintf(s, sizeof(s), "%.1fC %.0f%%", (double)d.t, (double)d.rh);
            text(&font_m, 0, y, s);
            y += 26;
        }
        s[0] = '\0';
        if (d.p_ok) {
            snprintf(s, sizeof(s), "%.0fhPa", (double)d.p_hpa);
        }
        if (d.lux_ok) {
            snprintf(s + strlen(s), sizeof(s) - strlen(s), "%s%.0flx", s[0] ? " " : "", (double)d.lux);
        }
        if (s[0]) {
            text(&font_s, 0, y, s);
            y += ROW;
        }
        // no space for this line with a third DS18B20
        if (d.iaq_ok && d.n_ow <= 2) {
            nl_iaq_text(s, sizeof(s), d.iaq, d.iaq_acc);
            text(&font_s, 0, y, s);
            y += ROW;
        }
        // DS18B20: two in each line
        for (int i = 0; i < d.n_ow && i < DISP_OW_MAX; i++) {
            if (d.ow_ok[i]) {
                snprintf(s, sizeof(s), "%d:%.1fC", i + 1, (double)d.ow_t[i]);
            } else {
                snprintf(s, sizeof(s), "%d:--", i + 1);
            }
            text(&font_s, (i % 2) * (W / 2), y, s);
            if (i % 2 == 1 || i == d.n_ow - 1) {
                y += ROW;
            }
        }
    } else {
        if (have_time) {
            struct tm tm;
            nl_local(utc, &d.tz, &tm);
            if (seconds) {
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
        y = 36 + ROW;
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
        if (d.lux_ok) {
            snprintf(s, sizeof(s), "%.0f lx", (double)d.lux);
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
    }
    const char *st = d.two_hubs              ? "2 hubs reply!"
                     : ts == NL_TIME_NONE    ? "no time yet"
                     : ts == NL_TIME_RTC     ? "RTC, no hub time"
                     : ts == NL_TIME_NO_HUB  ? "no hub"
                     : ts == NL_TIME_EXPIRED ? "no hub"
                                             : NULL;
    if (st) {
        text(&font_s, 0, H - 16, st);
    }
    if (test_left & 1) {
        fb_fill(&fb, W - 8, H - 8, W - 1, H - 1, true);   // rk epdpartial: a square that changes
    }
    flush();

    // next wake: the next second or minute boundary of the shown clock
    int64_t step = seconds ? 1000 : 60000;
    if (have_time) {
        return step - nl_utc_ms(d.utc_at_sync, d.uptime_at_sync_ms, now_ms) % step;
    }
    return step;
}

static void thread_fn(void *a, void *b, void *c)
{
    for (;;) {
        int64_t wait = hold ? 1000 : render();
        if (test_left > 0 && !hold) {
            test_left--;
            wait = 100;
        }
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
    struct display_capabilities caps;
    display_get_capabilities(dev, &caps);
    epd = (caps.screen_info & SCREEN_INFO_EPD) != 0;
    if (caps.current_pixel_format == PIXEL_FORMAT_MONO10 && (caps.screen_info & SCREEN_INFO_MONO_VTILED) &&
        (caps.screen_info & SCREEN_INFO_MONO_MSB_FIRST)) {
        fb.fmt = FB_VTILED_MSB_WHITE1;
    } else if (caps.current_pixel_format == PIXEL_FORMAT_MONO01 && !(caps.screen_info & SCREEN_INFO_MONO_VTILED)) {
        fb.fmt = FB_ROWS_LSB_WHITE1;   // ls0xx (VERIFIED 2026-12-05)
    } else {
        LOG_ERR("event=format_not_supported pixel_format=0x%x screen_info=0x%x", caps.current_pixel_format,
                caps.screen_info);
        return -ENOTSUP;
    }
    if (caps.x_resolution != W || caps.y_resolution != H) {
        LOG_WRN("event=size_mismatch x=%u y=%u", caps.x_resolution, caps.y_resolution);
    }
    k_thread_create(&disp_thread, disp_stack, K_THREAD_STACK_SIZEOF(disp_stack), thread_fn, NULL, NULL, NULL,
                    K_LOWEST_APPLICATION_THREAD_PRIO, 0, K_NO_WAIT);
    k_thread_name_set(&disp_thread, "display");
    LOG_INF("event=started epd=%d format=%d seconds=%d", epd, fb.fmt, seconds && !epd);
    return 0;
}

void display_stats(uint32_t *full, uint32_t *partial, int64_t *full_ms, int64_t *partial_ms)
{
    *full = n_full;
    *partial = n_partial;
    *full_ms = last_full_ms;
    *partial_ms = last_partial_ms;
}

void display_hold(bool h)
{
    hold = h;
    k_sem_give(&wake);
}

void display_test_partial(int n)
{
    test_left = n;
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
