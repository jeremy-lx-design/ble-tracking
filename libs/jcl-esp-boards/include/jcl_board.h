/*
 * jcl-esp-boards: what this board has, found at boot (Kconfig board profile
 * + probing for optional parts like touch or an OLED), and its pins.
 * Board sdkconfig fragments: boards/<id>.defaults.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JCL_BOARD_CAP_LED    0x01 /* RGB status LED */
#define JCL_BOARD_CAP_BUTTON 0x02
#define JCL_BOARD_CAP_SCREEN 0x04 /* any display (graphic or text) */
#define JCL_BOARD_CAP_AMOLED 0x08 /* 536x240 graphic display */
#define JCL_BOARD_CAP_OLED   0x10 /* 2-line text display */
#define JCL_BOARD_CAP_TOUCH  0x20

#if CONFIG_JCL_BOARD_WS_AMOLED_191
/* RM67162 QSPI panel */
#define JCL_BOARD_LCD_CS  6
#define JCL_BOARD_LCD_CLK 47
#define JCL_BOARD_LCD_D0  18
#define JCL_BOARD_LCD_D1  7
#define JCL_BOARD_LCD_D2  48
#define JCL_BOARD_LCD_D3  5
#define JCL_BOARD_LCD_RST 17
/* shared I2C (IMU, touch) */
#define JCL_BOARD_I2C_SDA 40
#define JCL_BOARD_I2C_SCL 39
#elif CONFIG_JCL_OLED_SSD1306
#define JCL_BOARD_I2C_SDA CONFIG_JCL_OLED_SDA
#define JCL_BOARD_I2C_SCL CONFIG_JCL_OLED_SCL
#endif

/* Probe optional parts. Call once at boot. */
void jcl_board_init(void);

uint32_t jcl_board_caps(void);
void jcl_board_add_caps(uint32_t caps);

/* "devkit", "ws-amoled-191", ... (CONFIG_JCL_BOARD_ID) */
const char *jcl_board_id(void);

/* Touch: true while touched, with coordinates in panel space (536x240, unrotated). */
bool jcl_board_touch_read(int *x, int *y);

/* Shared I2C bus handle (i2c_master_bus_handle_t), NULL if the board has none. */
void *jcl_board_i2c_bus(void);

#ifdef __cplusplus
}
#endif
