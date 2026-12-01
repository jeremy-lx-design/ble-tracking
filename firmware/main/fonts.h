#pragma once

#include <stdint.h>

/* Monospace bitmap font, ASCII 32..126. Glyph c: bits + (c - 32) * h * bpr. */
typedef struct {
    uint8_t w, h, bpr;
    const uint8_t *bits;
} font_t;

extern const font_t font_8x16, font_12x24, font_16x32;
