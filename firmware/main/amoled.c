/*
 * RM67162 AMOLED, 536x240 landscape, QSPI. No frame buffer: each frame is
 * painted in 16-line strips into one internal DMA buffer and sent strip by
 * strip, so the whole display costs ~17 KB of RAM, allocated statically.
 */
#include "amoled.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "jcl_fonts.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jcl_no_heap.h"

static const char *TAG = "amoled";

#define PIN_CS  6
#define PIN_CLK 47
#define PIN_D0  18
#define PIN_D1  7
#define PIN_D2  48
#define PIN_D3  5
#define PIN_RST 17

#define STRIP   16
#define OP_CMD   0x02u
#define OP_COLOR 0x32u

/* RGB565, byte-swapped for the panel (it takes the high byte first). */
#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define SW(c)        ((uint16_t)((((c) >> 8) & 0xff) | (((c) & 0xff) << 8)))

static const uint16_t C_BG     = SW(RGB(0, 0, 0)); /* true black: no burn-in, no power */
static const uint16_t C_HEADER = SW(RGB(18, 26, 40));
static const uint16_t C_TEXT   = SW(RGB(225, 230, 235));
static const uint16_t C_DIM    = SW(RGB(115, 125, 140));
static const uint16_t C_ACCENT = SW(RGB(70, 150, 255));
static const uint16_t C_SEL    = SW(RGB(28, 64, 130));
static const uint16_t C_OK     = SW(RGB(90, 210, 130));
static const uint16_t C_WARN   = SW(RGB(245, 185, 70));
static const uint16_t C_BAD    = SW(RGB(240, 85, 85));
static const uint16_t C_TOAST  = SW(RGB(30, 90, 190));

#define HDR_H   44
#define ROW_Y0  50
#define ROW_H   34
#define VISIBLE 5
#define FOOT_Y  220

static esp_lcd_panel_io_handle_t s_io;
static uint16_t s_buf[AMOLED_W * STRIP] __attribute__((aligned(4)));
static SemaphoreHandle_t s_done;
static StaticSemaphore_t s_done_buf;
static bool s_ok, s_flip;
static int s_first; /* first visible row */
static int s_sy;    /* strip being painted */

static bool on_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &hp);
    return hp == pdTRUE;
}

static void cmd(uint8_t c, const uint8_t *p, int n)
{
    esp_lcd_panel_io_tx_param(s_io, (int)((OP_CMD << 24) | ((uint32_t)c << 8)), p, n);
}

static void madctl(void)
{
    /* 0xF0 = landscape as on the Waveshare demo; flipping 180 degrees toggles MY and MX. */
    uint8_t v = s_flip ? 0x30 : 0xF0;
    cmd(0x36, &v, 1);
}

bool amoled_init(void)
{
    gpio_config_t rst = { .pin_bit_mask = 1ULL << PIN_RST, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&rst);
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    spi_bus_config_t bus = {
        .sclk_io_num = PIN_CLK,
        .data0_io_num = PIN_D0,
        .data1_io_num = PIN_D1,
        .data2_io_num = PIN_D2,
        .data3_io_num = PIN_D3,
        .max_transfer_sz = AMOLED_W * STRIP * 2 + 16,
    };
    if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGE(TAG, "spi bus");
        return false;
    }
    s_done = xSemaphoreCreateBinaryStatic(&s_done_buf);
    esp_lcd_panel_io_spi_config_t io = {
        .cs_gpio_num = PIN_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_done,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags.quad_mode = true,
    };
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io, &s_io) != ESP_OK) {
        ESP_LOGE(TAG, "panel io");
        return false;
    }
    cmd(0x11, NULL, 0); /* sleep out */
    vTaskDelay(pdMS_TO_TICKS(120));
    madctl();
    cmd(0x3A, (const uint8_t[]){ 0x55 }, 1); /* RGB565 */
    cmd(0x2A, (const uint8_t[]){ 0x00, 0x00, (AMOLED_W - 1) >> 8, (AMOLED_W - 1) & 0xff }, 4);
    cmd(0x2B, (const uint8_t[]){ 0x00, 0x00, (AMOLED_H - 1) >> 8, (AMOLED_H - 1) & 0xff }, 4);
    cmd(0x51, (const uint8_t[]){ 0x00 }, 1);
    s_ok = true;

    /* clear before turning on */
    memset(s_buf, 0, sizeof(s_buf));
    for (int y = 0; y < AMOLED_H; y += STRIP) {
        cmd(0x2A, (const uint8_t[]){ 0, 0, (AMOLED_W - 1) >> 8, (AMOLED_W - 1) & 0xff }, 4);
        cmd(0x2B, (const uint8_t[]){ y >> 8, y & 0xff, (y + STRIP - 1) >> 8, (y + STRIP - 1) & 0xff }, 4);
        esp_lcd_panel_io_tx_color(s_io, (int)((OP_COLOR << 24) | (0x2Cu << 8)), s_buf, sizeof(s_buf));
        xSemaphoreTake(s_done, pdMS_TO_TICKS(200));
    }
    cmd(0x29, NULL, 0); /* display on */
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_LOGI(TAG, "ready");
    return true;
}

void amoled_power(bool on)
{
    if (!s_ok) return;
    cmd(on ? 0x29 : 0x28, NULL, 0);
}

void amoled_brightness(int pct)
{
    if (!s_ok) return;
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    uint8_t v = (uint8_t)(pct * 255 / 100);
    cmd(0x51, &v, 1);
}

void amoled_flip(bool flip)
{
    s_flip = flip;
    if (s_ok) madctl();
}

/* ---- painting (clipped to the current strip) ---------------------- */

static void fill(int x, int y, int w, int h, uint16_t c)
{
    int y0 = y > s_sy ? y : s_sy, y1 = y + h < s_sy + STRIP ? y + h : s_sy + STRIP;
    if (x < 0) { w += x; x = 0; }
    if (x + w > AMOLED_W) w = AMOLED_W - x;
    for (int py = y0; py < y1; py++) {
        uint16_t *row = &s_buf[(py - s_sy) * AMOLED_W + x];
        for (int i = 0; i < w; i++) row[i] = c;
    }
}

/* Draws at most maxw pixels of text; returns the width drawn. */
static int text(int x, int y, const jcl_font_t *f, const char *s, uint16_t c, int maxw)
{
    if (y >= s_sy + STRIP || y + f->h <= s_sy) {
        int n = (int)strlen(s) * f->w;
        return n < maxw ? n : maxw / f->w * f->w;
    }
    int drawn = 0;
    for (; *s && drawn + f->w <= maxw; s++, x += f->w, drawn += f->w) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g = f->bits + (ch - 32) * f->h * f->bpr;
        for (int gy = 0; gy < f->h; gy++) {
            int py = y + gy;
            if (py < s_sy || py >= s_sy + STRIP) continue;
            const uint8_t *bits = g + gy * f->bpr;
            uint16_t *row = &s_buf[(py - s_sy) * AMOLED_W];
            for (int gx = 0; gx < f->w; gx++) {
                if ((bits[gx >> 3] >> (7 - (gx & 7))) & 1) {
                    int px = x + gx;
                    if (px >= 0 && px < AMOLED_W) row[px] = c;
                }
            }
        }
    }
    return drawn;
}

static int text_w(const jcl_font_t *f, const char *s, int maxw)
{
    int n = (int)strlen(s) * f->w;
    return n < maxw ? n : maxw / f->w * f->w;
}

static uint16_t level_color(int lvl)
{
    return lvl == LVL_BAD ? C_BAD : lvl == LVL_WARN ? C_WARN : C_OK;
}

static void paint(const ui_view_t *v)
{
    fill(0, s_sy, AMOLED_W, STRIP, C_BG);

    /* header */
    fill(0, 0, AMOLED_W, HDR_H, C_HEADER);
    int cw = v->corner[0] ? text_w(&jcl_font_12x24, v->corner, 220) : 0;
    text(14, 6, &jcl_font_16x32, v->title, C_TEXT, AMOLED_W - 40 - cw);
    if (cw) text(AMOLED_W - 14 - cw, 10, &jcl_font_12x24, v->corner, level_color(v->corner_level), cw);

    /* rows */
    for (int k = 0; k < VISIBLE; k++) {
        int i = s_first + k;
        if (i >= v->n_rows) break;
        const view_row_t *r = &v->rows[i];
        int y = ROW_Y0 + k * ROW_H;
        bool sel = i == v->sel;
        if (sel) fill(6, y - 2, AMOLED_W - 12, ROW_H - 2, C_SEL);
        uint16_t lc = r->kind == ROW_LOCKED ? C_DIM : r->kind == ROW_INFO ? C_DIM : C_TEXT;
        if (r->kind == ROW_BACK) lc = C_ACCENT;
        int vw = r->value[0] ? text_w(&jcl_font_12x24, r->value, 300) : 0;
        text(18, y + 3, &jcl_font_12x24, r->label, lc, AMOLED_W - 50 - vw);
        if (vw) {
            uint16_t vc = r->kind == ROW_LOCKED ? C_DIM : r->kind == ROW_INFO ? level_color(r->level) : C_TEXT;
            if (r->kind == ROW_INFO && r->level == LVL_OK) vc = C_TEXT;
            text(AMOLED_W - 18 - vw, y + 3, &jcl_font_12x24, r->value, vc, vw);
        }
    }
    /* scroll indicator */
    if (v->n_rows > VISIBLE) {
        int track = VISIBLE * ROW_H;
        int h = track * VISIBLE / v->n_rows;
        int y = ROW_Y0 + (track - h) * s_first / (v->n_rows - VISIBLE);
        fill(AMOLED_W - 5, y, 3, h, C_DIM);
    }

    /* footer */
    text(14, FOOT_Y + 2, &jcl_font_8x16, v->hint, C_DIM, AMOLED_W - 120);
    for (int i = 0; i < v->n_pages; i++) {
        fill(AMOLED_W - 20 - (v->n_pages - 1 - i) * 16, FOOT_Y + 6, 8, 8, i == v->page ? C_ACCENT : C_DIM);
    }

    /* toast */
    if (v->toast[0]) {
        fill(40, 78, AMOLED_W - 80, 84, v->toast_alert ? C_BAD : C_TOAST);
        const char *t = v->toast;
        char line[40];
        int len = (int)strlen(t), maxc = (AMOLED_W - 110) / jcl_font_12x24.w;
        if (len <= maxc) {
            text((AMOLED_W - text_w(&jcl_font_12x24, t, 999)) / 2, 108, &jcl_font_12x24, t, C_TEXT, AMOLED_W);
        } else {
            int cut = maxc;
            while (cut > 0 && t[cut] != ' ') cut--;
            if (cut == 0) cut = maxc;
            snprintf(line, sizeof(line), "%.*s", cut, t);
            text((AMOLED_W - text_w(&jcl_font_12x24, line, 999)) / 2, 92, &jcl_font_12x24, line, C_TEXT, AMOLED_W);
            t += cut + (t[cut] == ' ');
            snprintf(line, sizeof(line), "%.*s", maxc, t);
            text((AMOLED_W - text_w(&jcl_font_12x24, line, 999)) / 2, 122, &jcl_font_12x24, line, C_TEXT, AMOLED_W);
        }
    }
}

void amoled_render(const ui_view_t *v)
{
    if (!s_ok) return;
    if (v->sel < 0) {
        s_first = 0;
    } else {
        if (v->sel < s_first) s_first = v->sel;
        if (v->sel >= s_first + VISIBLE) s_first = v->sel - VISIBLE + 1;
    }
    if (s_first > v->n_rows - VISIBLE) s_first = v->n_rows - VISIBLE;
    if (s_first < 0) s_first = 0;

    for (s_sy = 0; s_sy < AMOLED_H; s_sy += STRIP) {
        paint(v);
        int y1 = s_sy + STRIP - 1;
        cmd(0x2A, (const uint8_t[]){ 0, 0, (AMOLED_W - 1) >> 8, (AMOLED_W - 1) & 0xff }, 4);
        cmd(0x2B, (const uint8_t[]){ s_sy >> 8, s_sy & 0xff, y1 >> 8, y1 & 0xff }, 4);
        esp_lcd_panel_io_tx_color(s_io, (int)((OP_COLOR << 24) | (0x2Cu << 8)), s_buf, sizeof(s_buf));
        xSemaphoreTake(s_done, pdMS_TO_TICKS(200));
    }
}

int amoled_hit(const ui_view_t *v, int x, int y)
{
    if (s_flip) {
        x = AMOLED_W - 1 - x;
        y = AMOLED_H - 1 - y;
    }
    if (y < HDR_H) return -2;
    if (y < ROW_Y0 - 2 || y >= ROW_Y0 + VISIBLE * ROW_H) return -1;
    int i = s_first + (y - ROW_Y0 + 2) / ROW_H;
    return i < v->n_rows ? i : -1;
}
