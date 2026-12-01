#include "ui.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "net.h"
#include "node_config.h"
#include "reporter.h"
#include "no_heap.h"

static const char *TAG = "ui";

#define TICK_MS            50
#define FACTORY_WARN_MS    3000
#define FACTORY_RESET_MS   10000
#define SHORT_PRESS_MAX_MS 1000
#define BRIGHT             16 /* 0..255; dev kit LEDs are very bright */
#define UI_STACK           3072

static led_strip_handle_t s_led;
static volatile int64_t s_identify_until_us;
static StackType_t s_stack[UI_STACK];
static StaticTask_t s_task;

static void led(uint8_t r, uint8_t g, uint8_t b)
{
    static uint32_t last = 0xffffffff;
    uint32_t rgb = (r << 16) | (g << 8) | b;
    if (!s_led || rgb == last) {
        return;
    }
    last = rgb;
    led_strip_set_pixel(s_led, 0, r, g, b);
    led_strip_refresh(s_led);
}

static void factory_reset(void)
{
    ESP_LOGW(TAG, "factory reset");
    led(BRIGHT * 4, 0, 0);
    node_config_factory_reset();
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static void ui_task(void *arg)
{
    uint32_t held_ms = 0;
    uint32_t t = 0;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        t += TICK_MS;

        bool pressed = CONFIG_BLETRACK_BUTTON_GPIO >= 0 &&
                       gpio_get_level(CONFIG_BLETRACK_BUTTON_GPIO) == 0;
        if (pressed) {
            held_ms += TICK_MS;
            if (held_ms >= FACTORY_RESET_MS) {
                factory_reset();
            }
        } else {
            if (held_ms > 0 && held_ms < SHORT_PRESS_MAX_MS) {
                static node_config_t c; /* ui task only */
                c = *node_config();
                c.led_enabled = !c.led_enabled;
                node_config_save(&c);
            }
            held_ms = 0;
        }

        bool blink_slow = (t / 1000) % 2;
        bool blink_fast = (t / 100) % 2;

        if (held_ms >= FACTORY_WARN_MS) {
            led(blink_fast ? BRIGHT * 2 : 0, 0, 0);
        } else if (esp_timer_get_time() < s_identify_until_us) {
            led(blink_fast ? BRIGHT * 4 : 0, blink_fast ? BRIGHT * 4 : 0,
                blink_fast ? BRIGHT * 4 : 0);
        } else if (!node_config()->led_enabled) {
            led(0, 0, 0);
        } else if (!node_config()->adopted) {
            led(0, 0, blink_slow ? BRIGHT : 0);                /* blue blink: unadopted */
        } else if (!net_connected()) {
            led(blink_slow ? BRIGHT : 0, blink_slow ? BRIGHT / 2 : 0, 0); /* amber: no wifi */
        } else if (!reporter_connected()) {
            led(0, blink_slow ? BRIGHT : 0, blink_slow ? BRIGHT : 0);     /* cyan: no mqtt */
        } else {
            led(0, BRIGHT / 2, 0);                            /* dim green: all good */
        }
    }
}

void ui_start(void)
{
    if (CONFIG_BLETRACK_LED_GPIO >= 0) {
        led_strip_config_t strip = {
            .strip_gpio_num = CONFIG_BLETRACK_LED_GPIO,
            .max_leds = 1,
            .led_model = LED_MODEL_WS2812,
        };
        led_strip_rmt_config_t rmt = {
            .resolution_hz = 10 * 1000 * 1000,
        };
        if (led_strip_new_rmt_device(&strip, &rmt, &s_led) != ESP_OK) {
            ESP_LOGW(TAG, "no LED on GPIO %d", CONFIG_BLETRACK_LED_GPIO);
            s_led = NULL;
        } else {
            led_strip_clear(s_led);
        }
    }
    if (CONFIG_BLETRACK_BUTTON_GPIO >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << CONFIG_BLETRACK_BUTTON_GPIO,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        gpio_config(&io);
    }
    xTaskCreateStatic(ui_task, "ui", UI_STACK, NULL, 3, s_stack, &s_task);
}

void ui_identify(int seconds)
{
    s_identify_until_us = esp_timer_get_time() + (int64_t)seconds * 1000000;
}
