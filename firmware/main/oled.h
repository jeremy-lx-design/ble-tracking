/* Optional 128x32 SSD1306 over I2C: the same views, two text lines at a time. */
#pragma once

#include <stdbool.h>

#include "view.h"

bool oled_init(void);
void oled_render(const ui_view_t *v);
void oled_power(bool on);
void oled_flip(bool flip);
