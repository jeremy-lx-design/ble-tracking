#pragma once

#include <stdint.h>

/* Monospace bitmap font, ASCII 32..126. Glyph c: bits + (c - 32) * h * bpr. */
typedef struct {
    uint8_t w, h, bpr;
    const uint8_t *bits;
} jcl_font_t;

extern const jcl_font_t jcl_font_8x16, jcl_font_12x24, jcl_font_16x32;
