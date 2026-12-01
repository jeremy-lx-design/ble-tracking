/*
 * What a screen shows, independent of the display: a title, a status corner
 * and a list of rows. The UI engine (ui.c) builds one; each display renders
 * it its own way (536x240 AMOLED, 2-line OLED, ...).
 */
#pragma once

#include <stdint.h>

#define VIEW_ROWS 28

typedef enum {
    ROW_INFO,     /* label: value, not selectable */
    ROW_ITEM,     /* selectable */
    ROW_BACK,     /* "< Back" */
    ROW_LOCKED,   /* selectable, but changed elsewhere (shown dimmed) */
} row_kind_t;

typedef enum { LVL_OK, LVL_WARN, LVL_BAD } level_t;

typedef struct {
    char    label[28];
    char    value[40];
    uint8_t kind;    /* row_kind_t */
    uint8_t level;   /* value colour, level_t */
} view_row_t;

typedef struct {
    char       title[28];
    char       corner[24];   /* top right: "Wi-Fi MQTT" ... */
    uint8_t    corner_level;
    view_row_t rows[VIEW_ROWS];
    int        n_rows;
    int        sel;          /* selected row, -1 = none (status pages) */
    char       hint[64];
    char       toast[64];    /* overlay message, empty = none */
    uint8_t    toast_alert;  /* draw the toast in red / flashing */
    uint8_t    page, n_pages;
} ui_view_t;
