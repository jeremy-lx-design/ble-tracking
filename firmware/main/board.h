/*
 * Board peripherals: what this board has, found at boot (Kconfig board
 * profile + probing for optional parts like touch or an OLED).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BOARD_CAP_LED    0x01 /* RGB status LED */
#define BOARD_CAP_BUTTON 0x02
#define BOARD_CAP_SCREEN 0x04 /* any display (graphic or text) */
#define BOARD_CAP_AMOLED 0x08 /* 536x240 graphic display */
#define BOARD_CAP_OLED   0x10 /* 2-line text display */
#define BOARD_CAP_TOUCH  0x20

/* Probe optional parts. Call once at boot, before settings / UI. */
void board_init(void);

uint32_t board_caps(void);
void board_add_caps(uint32_t caps);

/* "devkit", "ws-amoled-191", ... (also embedded in the firmware image, see proto) */
const char *board_id(void);

/* Touch: true while touched, with coordinates in panel space (536x240, unrotated). */
bool board_touch_read(int *x, int *y);

/* Shared I2C bus (NULL if the board has none). */
void *board_i2c_bus(void);
