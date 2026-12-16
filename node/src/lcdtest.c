// Diagnosis of the Sharp memory display (2026-12-05: only changing dots). Sends raw commands
// past the Zephyr ls0xx driver, with variants of the bit order and the chip select polarity.
// Shell: rk lcdtest <white|black|stripes|resume> [rev] [cslow]
#include <stdlib.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/shell/shell.h>

#include "display.h"

// only with the Sharp display in the devicetree (node 2 has an e-paper display since 2026-12-16)
#if DT_NODE_EXISTS(DT_NODELABEL(sharp_lcd))

#define LCD DT_NODELABEL(sharp_lcd)
#define W_BYTES (DT_PROP(LCD, width) / 8)
#define LINES DT_PROP(LCD, height)

static const struct device *const bus = DEVICE_DT_GET(DT_BUS(LCD));
static const struct gpio_dt_spec cs = SPI_CS_GPIOS_DT_SPEC_GET(LCD);

static uint8_t rev8(uint8_t b)
{
    b = (uint8_t)((b & 0xF0) >> 4 | (b & 0x0F) << 4);
    b = (uint8_t)((b & 0xCC) >> 2 | (b & 0x33) << 2);
    return (uint8_t)((b & 0xAA) >> 1 | (b & 0x55) << 1);
}

// one transaction: CS active, bytes (LSB first on the wire, as the datasheet), CS inactive
static int xfer(uint8_t *b, size_t n, bool rev, bool cs_low)
{
    if (rev) {
        for (size_t i = 0; i < n; i++) {
            b[i] = rev8(b[i]);
        }
    }
    struct spi_config cfg = {
        .frequency = DT_PROP(LCD, spi_max_frequency),
        .operation = SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_LSB,
    };
    gpio_pin_configure(cs.port, cs.pin, GPIO_OUTPUT);
    gpio_pin_set_raw(cs.port, cs.pin, cs_low ? 0 : 1);
    k_busy_wait(10);
    struct spi_buf sb = {.buf = b, .len = n};
    struct spi_buf_set set = {.buffers = &sb, .count = 1};
    int r = spi_write(bus, &cfg, &set);
    k_busy_wait(10);
    gpio_pin_set_raw(cs.port, cs.pin, cs_low ? 1 : 0);
    spi_release(bus, &cfg);
    return r;
}

static int cmd_lcdtest(const struct shell *sh, size_t argc, char **argv)
{
    bool rev = false, cs_low = false;
    for (size_t i = 2; i < argc; i++) {
        rev |= !strcmp(argv[i], "rev");
        cs_low |= !strcmp(argv[i], "cslow");
    }
    if (!strcmp(argv[1], "resume")) {
        gpio_pin_set_raw(cs.port, cs.pin, 0);
        display_hold(false);
        shell_print(sh, "display thread resumed");
        return 0;
    }
    display_hold(true);
    int r;
    if (!strcmp(argv[1], "drv")) {   // stripes through the Zephyr display API (ls0xx driver)
        static uint8_t fb[LINES * W_BYTES];
        for (int l = 0; l < LINES; l++) {
            memset(fb + l * W_BYTES, (l / 8) % 2 ? 0xFF : 0x00, W_BYTES);
        }
        struct display_buffer_descriptor d = {
            .buf_size = sizeof(fb), .width = W_BYTES * 8, .height = LINES, .pitch = W_BYTES * 8};
        r = display_write(DEVICE_DT_GET(LCD), 0, 0, &d, fb);
        shell_print(sh, "lcdtest drv: %d", r);
        return r;
    }
    if (!strcmp(argv[1], "white")) {
        uint8_t c[2] = {0x04, 0x00};   // M2 = clear all: white
        r = xfer(c, sizeof(c), rev, cs_low);
    } else {
        static uint8_t buf[2 + LINES * (W_BYTES + 2)];
        size_t n = 0;
        buf[n++] = 0x01;   // M0 = data update
        for (int l = 1; l <= LINES; l++) {
            buf[n++] = (uint8_t)l;   // line address, 1 based
            for (int x = 0; x < W_BYTES; x++) {
                // black: 0 = black pixel; stripes: 8 lines black, 8 lines white
                buf[n++] = !strcmp(argv[1], "black") ? 0x00 : ((l - 1) / 8) % 2 ? 0xFF : 0x00;
            }
            buf[n++] = 0x00;   // dummy byte after each line
        }
        buf[n++] = 0x00;   // trailer
        r = xfer(buf, n, rev, cs_low);
    }
    shell_print(sh, "lcdtest %s rev=%d cslow=%d: %d (display thread on hold; 'rk lcdtest resume')", argv[1], rev,
                cs_low, r);
    return r;
}

SHELL_SUBCMD_ADD((rk), lcdtest, NULL, "<white|black|stripes|drv|resume> [rev] [cslow]  display test",
                 cmd_lcdtest, 2, 2);

#endif   // sharp_lcd
