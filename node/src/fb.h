// Monochrome framebuffer for the Sharp memory display (no Zephyr; host test test/test_logic.c).
// Format of the ls0xx driver (VERIFIED 2026-12-05 with "rk lcdtest drv"): one row after the
// other, 1 bit for each pixel, the least significant bit is the left pixel, 1 = white.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t *buf;
    int w, h;          // w: a multiple of 8
} fb_t;

// font: Zephyr CFB format "MONO_VPACKED" (zephyr/subsys/fb/cfb_fonts.c): for each column the
// pixels from the top, packed in bytes, the least significant bit first. Characters 32..126.
typedef struct {
    const uint8_t *data;
    uint8_t w, h;
} fb_font_t;

void fb_clear(fb_t *f);                          // all white
void fb_px(fb_t *f, int x, int y, bool black);   // outside: ignored
bool fb_get(const fb_t *f, int x, int y);        // true = black
void fb_fill(fb_t *f, int x0, int y0, int x1, int y1, bool black);   // inclusive
void fb_rect(fb_t *f, int x0, int y0, int x1, int y1);              // black frame
int fb_text(fb_t *f, const fb_font_t *font, int x, int y, const char *s);   // returns end x
