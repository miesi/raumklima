// Diagnosis of the e-paper display (2026-12-16: nothing visible, a full refresh took 20 ms, thus
// the driver never saw BUSY high). Hardware reset, then the SSD1681 software reset (0x12), then
// BUSY is sampled for 2 s. A working controller sets BUSY high for some ms after 0x12.
// Shell: rk epdtest
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/mipi_dbi.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "display.h"

#if DT_NODE_EXISTS(DT_NODELABEL(epd))

#define EPD DT_NODELABEL(epd)
#define SWRESET 0x12

static const struct device *const mipi = DEVICE_DT_GET(DT_PARENT(EPD));
static const struct gpio_dt_spec busy = GPIO_DT_SPEC_GET(EPD, busy_gpios);
static const struct mipi_dbi_config dbi = {
    .mode = MIPI_DBI_MODE_SPI_4WIRE,
    .config = MIPI_DBI_SPI_CONFIG_DT(EPD, SPI_OP_MODE_MASTER | SPI_WORD_SET(8), 0),
};

// BUSY for at most max_ms: returns ms with BUSY high, *first_high_ms the first ms it was high
static int sample(int max_ms, int *first_high_ms, int *high_at_end)
{
    int high = 0;
    *first_high_ms = -1;
    for (int ms = 0; ms < max_ms; ms++) {
        int v = gpio_pin_get_dt(&busy);
        if (v > 0) {
            high++;
            if (*first_high_ms < 0) {
                *first_high_ms = ms;
            }
        }
        *high_at_end = v;
        k_msleep(1);
    }
    return high;
}

static int cmd_epdtest(const struct shell *sh, size_t argc, char **argv)
{
    display_hold(true);
    k_msleep(100);   // the display thread is between two refreshes now
    int first, end;
    shell_print(sh, "BUSY now: %d (logical, 1 = busy)", gpio_pin_get_dt(&busy));
    int r = mipi_dbi_reset(mipi, 10);
    shell_print(sh, "hardware reset: result %d", r);
    int h = sample(100, &first, &end);
    shell_print(sh, "  100 ms after the reset: BUSY high %d ms (first at %d ms), at the end %d", h, first, end);
    r = mipi_dbi_command_write(mipi, &dbi, SWRESET, NULL, 0);
    mipi_dbi_release(mipi, &dbi);
    shell_print(sh, "command 0x12 (software reset): result %d", r);
    h = sample(2000, &first, &end);
    shell_print(sh, "  2 s after 0x12: BUSY high %d ms (first at %d ms), at the end %d", h, first, end);
    shell_print(sh, "%s", h > 0 ? "the controller answers on BUSY" : "BUSY never high: no answer (wiring, supply, pins)");
    display_hold(false);
    return 0;
}

SHELL_SUBCMD_ADD((rk), epdtest, NULL, "e-paper: reset, command 0x12, BUSY for 2 s", cmd_epdtest, 1, 0);

#endif   // epd
