#include "ui.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "amoled.h"
#include "board.h"
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "net.h"
#include "netguard.h"
#include "node_config.h"
#include "oled.h"
#include "ota.h"
#include "reporter.h"
#include "settings.h"
#include "stats.h"
#include "view.h"
#include "jcl_no_heap.h"

static const char *TAG = "ui";

#define TICK_MS          20
#define LONG_MS          600
#define FACTORY_WARN_MS  3000
#define FACTORY_RESET_MS 10000
#define TAP_SLOP         25
#define SWIPE_MIN        40
#define IDLE_BACK_MS     30000
#define TOAST_MS         2500
#define BRIGHT           16 /* LED, 0..255 */
#define UI_STACK         6144
#define N_PAGES          3

typedef enum { EV_NONE, EV_NEXT, EV_PREV, EV_OK, EV_BACK, EV_PAGE_NEXT, EV_PAGE_PREV, EV_TAP } ev_t;
typedef enum { S_STATUS, S_MENU, S_GROUP, S_EDIT, S_CONFIRM } scr_t;

static StackType_t s_stack[UI_STACK];
static StaticTask_t s_task;
static led_strip_handle_t s_led;

static bool s_amoled, s_oled, s_touch;
static ui_view_t s_view;
static scr_t s_scr;
static int s_page, s_sel;
static const char *s_groups[16];
static int s_n_groups, s_group;
static const setting_t *s_items[SETTINGS_MAX];
static int s_n_items;
static const setting_t *s_edit;
static int32_t s_vals[VIEW_ROWS];
static int s_n_vals;

static bool s_awake = true;
static int64_t s_last_input;
static char s_toast[64];
static int64_t s_toast_until;
static bool s_toast_alert;
static volatile int64_t s_identify_until;
static volatile bool s_changed;
static volatile set_src_t s_change_src;
static volatile int s_change_idx = -1;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void ui_toast(const char *msg)
{
    snprintf(s_toast, sizeof(s_toast), "%s", msg);
    s_toast_alert = false;
    s_toast_until = now_ms() + TOAST_MS;
}

void ui_identify(int seconds)
{
    s_identify_until = esp_timer_get_time() + (int64_t)seconds * 1000000;
}

static void on_settings(const uint32_t *changed, set_src_t src, void *ctx)
{
    int first = -1;
    for (int i = 0; i < settings_count() && first < 0; i++) {
        if (changed[i / 32] & (1u << (i % 32))) first = i;
    }
    s_change_idx = first;
    s_change_src = src;
    s_changed = true;
}

/* ---- LED (boards without a screen) -------------------------------- */

static void led(uint8_t r, uint8_t g, uint8_t b)
{
    static uint32_t last = 0xffffffff;
    uint32_t rgb = (r << 16) | (g << 8) | b;
    if (!s_led || rgb == last) return;
    last = rgb;
    led_strip_set_pixel(s_led, 0, r, g, b);
    led_strip_refresh(s_led);
}

static void led_update(uint32_t t, int held_ms)
{
    bool slow = (t / 1000) % 2, fast = (t / 100) % 2;
    const node_config_t *c = node_config();
    if (held_ms >= FACTORY_WARN_MS) led(fast ? BRIGHT * 2 : 0, 0, 0);
    else if (esp_timer_get_time() < s_identify_until) led(fast ? BRIGHT * 4 : 0, fast ? BRIGHT * 4 : 0, fast ? BRIGHT * 4 : 0);
    else if (!c->led_enabled) led(0, 0, 0);
    else if (!c->adopted) led(0, 0, slow ? BRIGHT : 0);                        /* blue blink: unadopted */
    else if (!net_connected()) led(slow ? BRIGHT : 0, slow ? BRIGHT / 2 : 0, 0); /* amber: no wifi */
    else if (!reporter_connected()) led(0, slow ? BRIGHT : 0, slow ? BRIGHT : 0); /* cyan: no mqtt */
    else led(0, BRIGHT / 2, 0);                                                  /* green: all good */
}

/* ---- views --------------------------------------------------------- */

static view_row_t *row(const char *label, uint8_t kind)
{
    if (s_view.n_rows >= VIEW_ROWS) return &s_view.rows[VIEW_ROWS - 1];
    view_row_t *r = &s_view.rows[s_view.n_rows++];
    snprintf(r->label, sizeof(r->label), "%s", label);
    r->value[0] = 0;
    r->kind = kind;
    r->level = LVL_OK;
    return r;
}

static void uptime(char *buf, int cap)
{
    int64_t s = esp_timer_get_time() / 1000000;
    if (s >= 86400) snprintf(buf, cap, "%lld d %lld h", s / 86400, s % 86400 / 3600);
    else if (s >= 3600) snprintf(buf, cap, "%lld h %lld min", s / 3600, s % 3600 / 60);
    else snprintf(buf, cap, "%lld min", s / 60);
}

static const char *list_hint(void)
{
    return s_touch ? "Tap to choose, swipe to scroll, tap the title to go back"
                   : "Press: next      Hold: select";
}

static void build_status(void)
{
    const node_config_t *c = node_config();
    bool wifi = net_connected(), mqtt = reporter_connected();
    snprintf(s_view.title, sizeof(s_view.title), "%s", c->name);
    if (!c->adopted) { snprintf(s_view.corner, sizeof(s_view.corner), "not adopted"); s_view.corner_level = LVL_WARN; }
    else if (!wifi) { snprintf(s_view.corner, sizeof(s_view.corner), "no Wi-Fi"); s_view.corner_level = LVL_BAD; }
    else if (!mqtt) { snprintf(s_view.corner, sizeof(s_view.corner), "no server"); s_view.corner_level = LVL_WARN; }
    else { snprintf(s_view.corner, sizeof(s_view.corner), "online"); s_view.corner_level = LVL_OK; }
    s_view.page = s_page;
    s_view.n_pages = N_PAGES;
    s_view.sel = -1;
    snprintf(s_view.hint, sizeof(s_view.hint), "%s",
             s_touch ? "Tap for settings, swipe sideways for more" : "Press: next page      Hold: settings");
    view_row_t *r;
    char ip[20];
    switch (s_page) {
    case 0:
        r = row("Wi-Fi", ROW_INFO);
        if (netguard_trial_left_s() > 0 && !(wifi && mqtt)) {
            snprintf(r->value, sizeof(r->value), "New settings, revert in %d s", netguard_trial_left_s());
            r->level = LVL_WARN;
        } else if (wifi) snprintf(r->value, sizeof(r->value), "Connected, %d dBm", net_rssi());
        else if (!c->wifi_ssid[0]) { snprintf(r->value, sizeof(r->value), "Not set up"); r->level = LVL_WARN; }
        else { snprintf(r->value, sizeof(r->value), "Connecting..."); r->level = LVL_BAD; }
        r = row("Server", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", mqtt ? "Connected" : c->mqtt_uri[0] ? "Offline" : "Not set up");
        if (!mqtt) r->level = LVL_WARN;
        r = row("System", ROW_INFO);
        if (c->adopted) snprintf(r->value, sizeof(r->value), "%s", c->system_id);
        else { snprintf(r->value, sizeof(r->value), "Adopt it in the app"); r->level = LVL_WARN; }
        r = row("Radio", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%lu adv/s, %u devices", (unsigned long)g_stats.adv_per_s, g_stats.devices);
        r = row("Up", ROW_INFO);
        uptime(r->value, sizeof(r->value));
        break;
    case 1:
        net_ip(ip, sizeof(ip));
        r = row("IP", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", wifi ? ip : "-");
        r = row("Network", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", c->wifi_ssid[0] ? c->wifi_ssid : "-");
        r = row("Signal", ROW_INFO);
        if (wifi) snprintf(r->value, sizeof(r->value), "%d dBm", net_rssi()); else snprintf(r->value, sizeof(r->value), "-");
        r = row("Broker", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%.39s", c->mqtt_uri[0] ? c->mqtt_uri : "-");
        r = row("Node ID", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", node_id());
        break;
    default: {
        const esp_partition_t *run = esp_ota_get_running_partition();
        r = row("Firmware", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", esp_app_get_description()->version);
        r = row("Board", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s", board_id());
        r = row("Slot", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%s, update %s", run ? run->label : "?", ota_state());
        r = row("Memory", ROW_INFO);
        snprintf(r->value, sizeof(r->value), "%lu KB free, min %lu", (unsigned long)(esp_get_free_heap_size() / 1024),
                 (unsigned long)(esp_get_minimum_free_heap_size() / 1024));
        r = row("Role", ROW_INFO);
        settings_format_current(settings_find("role"), r->value, sizeof(r->value));
        break;
    }
    }
}

static void build_groups(void)
{
    s_n_groups = 0;
    for (int i = 0; i < settings_count(); i++) {
        const setting_t *s = settings_at(i);
        if (!settings_available(s)) continue;
        bool seen = false;
        for (int g = 0; g < s_n_groups; g++) seen |= strcmp(s_groups[g], s->group) == 0;
        if (!seen && s_n_groups < 16) s_groups[s_n_groups++] = s->group;
    }
}

static void build_items(void)
{
    s_n_items = 0;
    for (int i = 0; i < settings_count(); i++) {
        const setting_t *s = settings_at(i);
        if (settings_available(s) && strcmp(s->group, s_groups[s_group]) == 0) s_items[s_n_items++] = s;
    }
}

static bool locked(const setting_t *s)
{
    return (s->flags & (SETF_NO_LOCAL | SETF_SECRET)) || s->type == SET_STR;
}

static void add_val(int32_t v)
{
    for (int i = 0; i < s_n_vals; i++) if (s_vals[i] == v) return;
    if (s_n_vals < VIEW_ROWS - 1) s_vals[s_n_vals++] = v;
}

static void build_vals(void)
{
    const setting_t *s = s_edit;
    int32_t cur = settings_get_int(s);
    s_n_vals = 0;
    if (s->type == SET_BOOL || s->type == SET_ENUM) {
        for (int32_t v = s->min; v <= s->max; v++) add_val(v);
    } else if (s->n_presets) {
        for (int i = 0; i < s->n_presets; i++) add_val(s->presets[i]);
        add_val(cur);
    } else {
        int32_t step = s->step > 0 ? s->step : 1;
        for (int k = -6; k <= 6; k++) {
            int64_t v = (int64_t)cur + (int64_t)k * step;
            if (v >= s->min && v <= s->max) add_val((int32_t)v);
        }
    }
    for (int i = 1; i < s_n_vals; i++) { /* sort */
        int32_t v = s_vals[i];
        int j = i - 1;
        while (j >= 0 && s_vals[j] > v) { s_vals[j + 1] = s_vals[j]; j--; }
        s_vals[j + 1] = v;
    }
}

static void build_view(void)
{
    memset(&s_view, 0, sizeof(s_view));
    s_view.sel = s_sel;
    switch (s_scr) {
    case S_STATUS:
        build_status();
        return;
    case S_MENU:
        snprintf(s_view.title, sizeof(s_view.title), "Settings");
        row("< Back", ROW_BACK);
        for (int g = 0; g < s_n_groups; g++) row(s_groups[g], ROW_ITEM);
        row("Identify (flash 10 s)", ROW_ITEM);
        row("Restart", ROW_ITEM);
        break;
    case S_GROUP:
        snprintf(s_view.title, sizeof(s_view.title), "%s", s_groups[s_group]);
        row("< Back", ROW_BACK);
        for (int i = 0; i < s_n_items; i++) {
            view_row_t *r = row(s_items[i]->label, locked(s_items[i]) ? ROW_LOCKED : ROW_ITEM);
            settings_format_current(s_items[i], r->value, sizeof(r->value));
        }
        break;
    case S_EDIT: {
        snprintf(s_view.title, sizeof(s_view.title), "%s", s_edit->label);
        row("< Cancel", ROW_BACK);
        int32_t cur = settings_get_int(s_edit);
        for (int i = 0; i < s_n_vals; i++) {
            char v[40];
            settings_format(s_edit, s_vals[i], v, sizeof(v));
            view_row_t *r = row(v, ROW_ITEM);
            if (s_vals[i] == cur) snprintf(r->value, sizeof(r->value), "current");
        }
        if (s_edit->apply & SETA_REBOOT) snprintf(s_view.corner, sizeof(s_view.corner), "restarts");
        s_view.corner_level = LVL_WARN;
        break;
    }
    case S_CONFIRM:
        snprintf(s_view.title, sizeof(s_view.title), "Restart?");
        row("< Cancel", ROW_BACK);
        row("Restart now", ROW_ITEM);
        break;
    }
    snprintf(s_view.hint, sizeof(s_view.hint), "%s", list_hint());
}

/* ---- navigation ---------------------------------------------------- */

static void go(scr_t scr, int sel)
{
    s_scr = scr;
    s_sel = sel;
}

static void commit_value(int32_t v)
{
    static settings_txn_t t; /* ui task only */
    settings_begin(&t);
    settings_set_int(&t, s_edit, v);
    bool reboot = false;
    if (!settings_commit(&t, SRC_LOCAL, &reboot)) {
        ui_toast(t.error ? t.error : "Failed");
        s_toast_alert = true;
    } else if (reboot) {
        ui_toast("Saved, restarting...");
        settings_reboot_later(1500);
    } else {
        ui_toast("Saved");
    }
}

static void activate(void)
{
    switch (s_scr) {
    case S_STATUS:
        build_groups();
        go(S_MENU, 1);
        break;
    case S_MENU:
        if (s_sel == 0) go(S_STATUS, -1);
        else if (s_sel <= s_n_groups) { s_group = s_sel - 1; build_items(); go(S_GROUP, 1); }
        else if (s_sel == s_n_groups + 1) ui_identify(10);
        else go(S_CONFIRM, 0);
        break;
    case S_GROUP:
        if (s_sel == 0) { go(S_MENU, s_group + 1); break; }
        if (locked(s_items[s_sel - 1])) { ui_toast("Change this from the desktop app"); break; }
        s_edit = s_items[s_sel - 1];
        build_vals();
        {
            int32_t cur = settings_get_int(s_edit);
            int sel = 1;
            for (int i = 0; i < s_n_vals; i++) if (s_vals[i] == cur) sel = i + 1;
            go(S_EDIT, sel);
        }
        break;
    case S_EDIT: {
        int item = 1;
        for (int i = 0; i < s_n_items; i++) if (s_items[i] == s_edit) item = i + 1;
        if (s_sel > 0) commit_value(s_vals[s_sel - 1]);
        go(S_GROUP, item);
        break;
    }
    case S_CONFIRM:
        if (s_sel == 1) { ui_toast("Restarting..."); settings_reboot_later(800); }
        else go(S_MENU, s_n_groups + 2);
        break;
    }
}

static void back(void)
{
    switch (s_scr) {
    case S_MENU: go(S_STATUS, -1); break;
    case S_GROUP: go(S_MENU, s_group + 1); break;
    case S_EDIT: s_sel = 0; activate(); break;
    case S_CONFIRM: go(S_MENU, s_n_groups + 2); break;
    default: break;
    }
}

static void handle(ev_t ev, int x, int y)
{
    build_view(); /* row count for the current screen */
    int n = s_view.n_rows;
    if (s_scr == S_STATUS) {
        if (ev == EV_NEXT || ev == EV_PAGE_NEXT) s_page = (s_page + 1) % N_PAGES;
        else if (ev == EV_PREV || ev == EV_PAGE_PREV) s_page = (s_page + N_PAGES - 1) % N_PAGES;
        else if (ev == EV_OK || ev == EV_TAP) activate();
        return;
    }
    switch (ev) {
    case EV_NEXT: s_sel = (s_sel + 1) % n; break;
    case EV_PREV: s_sel = (s_sel + n - 1) % n; break;
    case EV_OK: activate(); break;
    case EV_BACK: back(); break;
    case EV_TAP: {
        int hit = amoled_hit(&s_view, x, y);
        if (hit == -2) back();
        else if (hit >= 0) { s_sel = hit; activate(); }
        break;
    }
    default: break;
    }
}

/* ---- task ------------------------------------------------------------ */

static void factory_reset(void)
{
    ESP_LOGW(TAG, "factory reset");
    led(BRIGHT * 4, 0, 0);
    node_config_factory_reset();
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static void wake(void)
{
    s_last_input = now_ms();
    if (s_awake) return;
    s_awake = true;
    if (s_amoled) {
        amoled_brightness(node_config()->display_brightness);
        amoled_power(true);
    }
    if (s_oled) oled_power(true);
}

static void sleep_screen(void)
{
    s_awake = false;
    if (s_amoled) amoled_power(false);
    if (s_oled) oled_power(false);
    go(S_STATUS, -1);
}

static void apply_display_settings(void)
{
    const node_config_t *c = node_config();
    if (s_amoled) {
        amoled_flip(c->display_flip);
        if (s_awake) amoled_brightness(c->display_brightness);
    }
    if (s_oled) oled_flip(c->display_flip);
}

static void ui_task(void *arg)
{
    bool screen = s_amoled || s_oled;
    int held = 0;
    bool long_fired = false, press_wakes = false;
    bool touching = false, touch_wakes = false;
    int tx0 = 0, ty0 = 0, tx = 0, ty = 0;
    int64_t t_down = 0, next_render = 0;
    uint32_t t = 0;
    bool dirty = true;
    s_last_input = now_ms();

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        t += TICK_MS;
        int64_t now = now_ms();
        ev_t ev = EV_NONE;
        int ex = 0, ey = 0;

        /* button */
        bool pressed = (board_caps() & BOARD_CAP_BUTTON) && gpio_get_level(CONFIG_BLETRACK_BUTTON_GPIO) == 0;
        if (pressed) {
            if (held == 0) press_wakes = screen && !s_awake;
            held += TICK_MS;
            if (press_wakes) wake();
            else if (held >= LONG_MS && !long_fired) {
                long_fired = true;
                if (screen) ev = EV_OK;
            }
            if (held >= FACTORY_RESET_MS) factory_reset();
            if (held >= FACTORY_WARN_MS) dirty = true;
        } else if (held) {
            if (!press_wakes && !long_fired) {
                if (screen) {
                    ev = EV_NEXT;
                } else {
                    static settings_txn_t tl; /* toggle the LED */
                    settings_begin(&tl);
                    settings_set_int(&tl, settings_find("led"), !node_config()->led_enabled);
                    settings_commit(&tl, SRC_LOCAL, NULL);
                }
            }
            if (held >= FACTORY_WARN_MS) dirty = true;
            held = 0;
            long_fired = false;
        }

        /* touch */
        if (s_touch) {
            int x, y;
            bool down = board_touch_read(&x, &y);
            if (down && !touching) {
                touching = true;
                touch_wakes = !s_awake;
                tx0 = tx = x;
                ty0 = ty = y;
                t_down = now;
                wake();
            } else if (down) {
                tx = x;
                ty = y;
            } else if (touching) {
                touching = false;
                int dx = tx - tx0, dy = ty - ty0;
                if (node_config()->display_flip) { dx = -dx; dy = -dy; }
                if (touch_wakes) {
                    /* the touch that woke the screen does nothing else */
                } else if (dx * dx + dy * dy < TAP_SLOP * TAP_SLOP) {
                    ev = now - t_down > 700 ? EV_OK : EV_TAP;
                    ex = tx0;
                    ey = ty0;
                } else if ((dy < 0 ? -dy : dy) > (dx < 0 ? -dx : dx)) {
                    if (dy <= -SWIPE_MIN) ev = EV_NEXT;
                    else if (dy >= SWIPE_MIN) ev = EV_PREV;
                } else {
                    if (dx <= -SWIPE_MIN) ev = EV_PAGE_NEXT;
                    else if (dx >= SWIPE_MIN) ev = EV_PAGE_PREV;
                }
            }
        }

        if (ev != EV_NONE) {
            wake();
            handle(ev, ex, ey);
            dirty = true;
        }

        if (s_changed) {
            s_changed = false;
            apply_display_settings();
            const setting_t *s = settings_at(s_change_idx);
            if (s && s_change_src != SRC_LOCAL && s_awake) {
                static const char *const srcs[] = { "boot", "app (BLE)", "app (MQTT)", "here", "OSC" };
                char msg[64];
                snprintf(msg, sizeof(msg), "%s changed from %s", s->label, srcs[s_change_src]);
                ui_toast(msg);
            }
            build_groups();
            if (s_scr == S_GROUP) build_items();
            dirty = true;
        }

        led_update(t, held);
        if (!screen) continue;

        bool identify = esp_timer_get_time() < s_identify_until;
        if (identify && !s_awake) wake();
        int timeout = node_config()->display_timeout_s;
        if (s_awake && timeout > 0 && now - s_last_input > (int64_t)timeout * 1000 && !identify) sleep_screen();
        if (s_scr != S_STATUS && now - s_last_input > IDLE_BACK_MS) { go(S_STATUS, -1); dirty = true; }
        if (!s_awake) continue;

        if (now >= next_render) dirty = true; /* live values */
        if (identify || s_toast_until > now - TICK_MS * 2) dirty = true;
        if (!dirty) continue;
        dirty = false;
        next_render = now + (s_oled && !s_amoled ? 500 : 1000);

        build_view();
        if (held >= FACTORY_WARN_MS) {
            snprintf(s_view.toast, sizeof(s_view.toast), "Keep holding to factory reset: %d s",
                     (FACTORY_RESET_MS - held + 999) / 1000);
            s_view.toast_alert = 1;
        } else if (identify) {
            snprintf(s_view.toast, sizeof(s_view.toast), ">>> %s <<<", node_config()->name);
            s_view.toast_alert = (t / 250) % 2;
        } else if (now < s_toast_until) {
            snprintf(s_view.toast, sizeof(s_view.toast), "%s", s_toast);
            s_view.toast_alert = s_toast_alert;
        }
        if (s_amoled) amoled_render(&s_view);
        if (s_oled) oled_render(&s_view);
    }
}

void ui_start(void)
{
    if (CONFIG_BLETRACK_LED_GPIO >= 0) {
        led_strip_config_t strip = { .strip_gpio_num = CONFIG_BLETRACK_LED_GPIO, .max_leds = 1,
                                     .led_model = LED_MODEL_WS2812 };
        led_strip_rmt_config_t rmt = { .resolution_hz = 10 * 1000 * 1000 };
        if (led_strip_new_rmt_device(&strip, &rmt, &s_led) != ESP_OK) {
            ESP_LOGW(TAG, "no LED on GPIO %d", CONFIG_BLETRACK_LED_GPIO);
            s_led = NULL;
        } else {
            led_strip_clear(s_led);
        }
    }
#if CONFIG_BLETRACK_DISPLAY_AMOLED
    amoled_flip(node_config()->display_flip);
    s_amoled = amoled_init();
    if (s_amoled) {
        amoled_brightness(node_config()->display_brightness);
        board_add_caps(BOARD_CAP_SCREEN | BOARD_CAP_AMOLED);
    }
#endif
    s_oled = oled_init();
    if (s_oled) {
        oled_flip(node_config()->display_flip);
        board_add_caps(BOARD_CAP_SCREEN | BOARD_CAP_OLED);
    }
    s_touch = s_amoled && (board_caps() & BOARD_CAP_TOUCH);
    s_sel = -1;
    build_groups();
    settings_subscribe(on_settings, NULL);
    xTaskCreateStatic(ui_task, "ui", UI_STACK, NULL, 3, s_stack, &s_task);
}
