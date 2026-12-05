#include "fb.h"

#include <string.h>

void fb_clear(fb_t *f)
{
    memset(f->buf, 0xFF, (size_t)(f->w / 8 * f->h));
}

void fb_px(fb_t *f, int x, int y, bool black)
{
    if (x < 0 || y < 0 || x >= f->w || y >= f->h) {
        return;
    }
    uint8_t *b = &f->buf[y * (f->w / 8) + x / 8];
    uint8_t m = (uint8_t)(1u << (x % 8));
    *b = black ? (uint8_t)(*b & ~m) : (uint8_t)(*b | m);
}

bool fb_get(const fb_t *f, int x, int y)
{
    return !(f->buf[y * (f->w / 8) + x / 8] & (1u << (x % 8)));
}

void fb_fill(fb_t *f, int x0, int y0, int x1, int y1, bool black)
{
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            fb_px(f, x, y, black);
        }
    }
}

void fb_rect(fb_t *f, int x0, int y0, int x1, int y1)
{
    fb_fill(f, x0, y0, x1, y0, true);
    fb_fill(f, x0, y1, x1, y1, true);
    fb_fill(f, x0, y0, x0, y1, true);
    fb_fill(f, x1, y0, x1, y1, true);
}

int fb_text(fb_t *f, const fb_font_t *font, int x, int y, const char *s)
{
    size_t glyph = (size_t)font->w * font->h / 8;
    for (; *s; s++, x += font->w) {
        unsigned char c = (unsigned char)*s;
        if (c < 32 || c > 126) {
            c = '?';
        }
        const uint8_t *g = font->data + (c - 32) * glyph;
        for (int gx = 0; gx < font->w; gx++) {
            for (int gy = 0; gy < font->h; gy++) {
                int bit = gx * font->h + gy;
                if (g[bit / 8] & (1u << (bit % 8))) {
                    fb_px(f, x + gx, y + gy, true);
                }
            }
        }
    }
    return x;
}
