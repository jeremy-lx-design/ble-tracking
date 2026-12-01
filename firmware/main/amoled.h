/* 536x240 RM67162 AMOLED over QSPI (Waveshare ESP32-S3-AMOLED-1.91). */
#pragma once

#include <stdbool.h>

#include "view.h"

#define AMOLED_W 536
#define AMOLED_H 240

bool amoled_init(void);
void amoled_render(const ui_view_t *v);
void amoled_power(bool on);
void amoled_brightness(int pct);
void amoled_flip(bool flip);

/* Row under a point (panel coordinates), -2 for the header, -1 for nothing. */
int amoled_hit(const ui_view_t *v, int x, int y);
