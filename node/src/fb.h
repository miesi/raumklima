// Monochrome framebuffer (no Zephyr; host test test/test_logic.c), two formats (README "Display"):
// - FB_ROWS_LSB_WHITE1 (Sharp ls0xx, VERIFIED 2026-12-05 with "rk lcdtest drv"): one row after
//   the other, the least significant bit is the left pixel, 1 = white.
// - FB_VTILED_MSB_WHITE1 (SSD16xx): one byte = 8 pixels on top of each other, byte index
//   (y / 8) * w + x, bit 7 = the top pixel, 1 = white (VERIFIED 2026-12-22 on the panel).
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { FB_ROWS_LSB_WHITE1 = 0, FB_VTILED_MSB_WHITE1 } fb_fmt_t;

typedef struct {
    uint8_t *buf;
    int w, h;          // rows: w a multiple of 8; vtiled: h a multiple of 8
    fb_fmt_t fmt;
} fb_t;

// font: Zephyr CFB format "MONO_VPACKED" (zephyr/subsys/fb/cfb_fonts.c): for each column the
// pixels from the top, packed in bytes, the least significant bit first. Characters 32..126.
typedef struct {
    const uint8_t *data;
    uint8_t w, h;
} fb_font_t;

int fb_size(const fb_t *f);                      // bytes
void fb_clear(fb_t *f);                          // all white
void fb_px(fb_t *f, int x, int y, bool black);   // outside: ignored
bool fb_get(const fb_t *f, int x, int y);        // true = black
void fb_fill(fb_t *f, int x0, int y0, int x1, int y1, bool black);   // inclusive
void fb_rect(fb_t *f, int x0, int y0, int x1, int y1);              // black frame
int fb_text(fb_t *f, const fb_font_t *font, int x, int y, const char *s);   // returns end x
// each font pixel as scale x scale pixels
int fb_text_scaled(fb_t *f, const fb_font_t *font, int x, int y, const char *s, int scale);
