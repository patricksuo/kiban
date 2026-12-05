// S6 mode test images (design/004 §7 S6). See s6_pattern.h.
#include "s6_pattern.h"

#include <string.h>

#define LINE_BYTES2 (S6_H / 2)   // bytes per native line of a 4 bpp buffer

static inline void put(uint8_t *buf, int px, int py, uint8_t level)
{
    uint8_t *b = buf + (size_t)(S6_W - 1 - px) * LINE_BYTES2 + py / 2;
    *b = (py & 1) ? (uint8_t)((*b & 0xF0) | level) : (uint8_t)((*b & 0x0F) | (level << 4));
}

int s6_get(const uint8_t *buf, int px, int py)
{
    uint8_t b = buf[(size_t)(S6_W - 1 - px) * LINE_BYTES2 + py / 2];
    return (py & 1) ? (b & 0x0F) : (b >> 4);
}

s6_region_t s6_region(int px, int py, int w, int h)
{
    s6_region_t r = {(uint16_t)(S6_W - (px + w)), (uint16_t)(S6_W - px), (uint16_t)(py / 4), (uint16_t)((py + h) / 4)};
    return r;
}

void s6_rect(uint8_t *buf, int px, int py, int w, int h, uint8_t level)
{
    int x0 = px < 0 ? 0 : px, y0 = py < 0 ? 0 : py;
    int x1 = px + w > S6_W ? S6_W : px + w, y1 = py + h > S6_H ? S6_H : py + h;
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++) put(buf, x, y, level & 15);
}

void s6_ramp(uint8_t *buf)
{
    for (int i = 0; i < 16; i++) s6_rect(buf, 0, i * 76, S6_W, 76, (uint8_t)i);
}

void s6_page(uint8_t *buf, int which)
{
    memset(buf, 0xFF, (size_t)S6_W * LINE_BYTES2);
    s6_rect(buf, which ? S6_W - 48 - 96 : 48, 32, 96, 96, 0);
    for (int i = 0, py = 160; py + 20 <= 1160; i++, py += 56) {
        int len = (which && (i & 1)) ? 300 : 588;
        s6_rect(buf, 48, py, len, 20, 0);
    }
}

void s6_checker(uint8_t *buf, int px, int py, int w, int h, int cell)
{
    for (int x = 0; x < w; x++)
        for (int y = 0; y < h; y++)
            if (px + x >= 0 && px + x < S6_W && py + y >= 0 && py + y < S6_H)
                put(buf, px + x, py + y, (((x / cell) + (y / cell)) & 1) ? 15 : 0);
}

void s6_copy_rect(uint8_t *dst, const uint8_t *src, int px, int py, int w, int h)
{
    for (int x = px; x < px + w && x < S6_W; x++)
        for (int y = py; y < py + h && y < S6_H; y++)
            if (x >= 0 && y >= 0) put(dst, x, y, (uint8_t)s6_get(src, x, y));
}
