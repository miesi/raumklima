// Test of the e-paper display (README "Display test"). It uses the lines directly, not the
// display driver. Shell: rk epdtest
#include <stdlib.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/mipi_dbi.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "display.h"
#include "nodelogic.h"

#if DT_NODE_EXISTS(DT_NODELABEL(epd))

#define EPD DT_NODELABEL(epd)
#define ROW_BYTES (DT_PROP(EPD, width) / 8)
#define ROWS DT_PROP(EPD, height)

static const struct device *const mipi = DEVICE_DT_GET(DT_PARENT(EPD));
static const struct gpio_dt_spec busy = GPIO_DT_SPEC_GET(EPD, busy_gpios);
static const struct mipi_dbi_config dbi = {
    .mode = MIPI_DBI_MODE_SPI_4WIRE,
    .config = MIPI_DBI_SPI_CONFIG_DT(EPD, SPI_OP_MODE_MASTER | SPI_WORD_SET(8), 0),
};
static int spi_err;   // first error of the SPI

static int64_t now_us(void)
{
    return k_ticks_to_us_floor64(k_uptime_ticks());
}

// Wait up to rise_ms for BUSY = high, then up to limit_ms for BUSY = low. Result: time that BUSY
// was high (us), 0 = never high, NL_EPD_TIMEOUT.
static int64_t busy_time(int rise_ms, int limit_ms)
{
    int64_t start = now_us();
    // no sleep in this loop: the pulse after a reset is only 0.33 ms
    while (gpio_pin_get_dt(&busy) <= 0) {
        if (now_us() - start > rise_ms * 1000LL) {
            return 0;
        }
    }
    int64_t rise = now_us();
    while (gpio_pin_get_dt(&busy) > 0) {
        int64_t t = now_us() - rise;
        if (t > limit_ms * 1000LL) {
            return NL_EPD_TIMEOUT;
        }
        if (t > 20000) {
            k_msleep(1);
        }
    }
    return MAX(now_us() - rise, 1);
}

static int busy_with_pull(gpio_flags_t pull)
{
    gpio_pin_configure_dt(&busy, GPIO_INPUT | pull);
    k_msleep(10);
    return gpio_pin_get_dt(&busy);
}

static void cmd(uint8_t c, const uint8_t *data, size_t len)
{
    int r = mipi_dbi_command_write(mipi, &dbi, c, data, len);
    mipi_dbi_release(mipi, &dbi);
    if (r < 0 && spi_err == 0) {
        spi_err = r;
    }
}
#define CMD(c, ...) cmd(c, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static void panel_init(void)
{
    CMD(0x01, (ROWS - 1) & 0xff, (ROWS - 1) >> 8, 0x00);         // number of lines
    CMD(0x11, 0x03);                                             // X and Y increase
    CMD(0x44, 0x00, ROW_BYTES - 1);                              // RAM X range (bytes)
    CMD(0x45, 0x00, 0x00, (ROWS - 1) & 0xff, (ROWS - 1) >> 8);   // RAM Y range
    CMD(0x3c, 0x05);                                             // border
    CMD(0x18, 0x80);                                             // internal temperature sensor
}

static int64_t fill(uint8_t value)
{
    uint8_t row[ROW_BYTES];
    memset(row, value, sizeof(row));
    // 0x24 = new image, 0x26 = old image: the same data
    for (int ram = 0x24; ram <= 0x26; ram += 2) {
        for (int y = 0; y < ROWS; y++) {
            CMD(0x4e, 0x00);
            CMD(0x4f, y & 0xff, y >> 8);
            cmd(ram, row, sizeof(row));
        }
    }
    CMD(0x22, 0xf7);   // full refresh, waveform of the panel (OTP)
    cmd(0x20, NULL, 0);
    int64_t t = busy_time(100, 10000);
    if (t == 0) {
        k_msleep(4000);   // the panel can show the image also with a defective BUSY line
    }
    return t;
}

static int cmd_epdtest(const struct shell *sh, size_t argc, char **argv)
{
    nl_epd_meas_t m = {0};
    spi_err = 0;

    display_hold(true);
    k_msleep(200);   // the display thread has written its image now
    for (int i = 0; i < 100 && gpio_pin_get_dt(&busy) > 0; i++) {
        k_msleep(100);
    }

    m.pull_up = busy_with_pull(GPIO_PULL_UP);
    m.pull_down = busy_with_pull(GPIO_PULL_DOWN);
    shell_print(sh, "BUSY: with pull-up %d, with pull-down %d", m.pull_up, m.pull_down);

    // the pull-down stays on during the test: an open line is low
    int r = mipi_dbi_reset(mipi, 10);
    m.reset_us = busy_time(50, 2000);
    shell_print(sh, "pulse on RST (result %d): BUSY high %lld us (good: 300)", r, m.reset_us);
    k_msleep(20);

    cmd(0x12, NULL, 0);
    m.swreset_us = busy_time(200, 2000);
    shell_print(sh, "command 0x12: BUSY high %lld us (good: 1800)", m.swreset_us);
    k_msleep(20);

    CMD(0x22, 0xc0);   // supply on, no refresh; without the data byte: full refresh
    cmd(0x20, NULL, 0);
    m.power_us = busy_time(100, 10000);
    shell_print(sh, "0x22 0xc0, 0x20: BUSY high %lld us (good: less than 1000000)", m.power_us);
    k_msleep(20);

    panel_init();
    static const char *const names[] = {"black", "white"};
    for (int i = 0; i < 2; i++) {
        m.refresh_us[i] = fill(i ? 0xff : 0x00);
        shell_print(sh, "%s: BUSY high %lld us (good: 3500000)", names[i], m.refresh_us[i]);
        k_msleep(1000);
    }
    gpio_pin_configure_dt(&busy, GPIO_INPUT);
    shell_print(sh, "result=%s spi=%d", nl_epd_result(&m), spi_err);
    shell_print(sh, "the redraw is off: kernel reboot cold");
    return 0;
}

SHELL_SUBCMD_ADD((rk), epdtest, NULL, "e-paper: lines, reset, command, 2 refreshes", cmd_epdtest, 1, 0);

static int cmd_epdpartial(const struct shell *sh, size_t argc, char **argv)
{
    int n = CLAMP(atoi(argv[1]), 1, 200);
    display_test_partial(n);
    shell_print(sh, "%d refreshes, then the usual display", n);
    return 0;
}

SHELL_SUBCMD_ADD((rk), epdpartial, NULL, "<n>: n refreshes with a small change", cmd_epdpartial, 2, 0);

#endif   // epd
