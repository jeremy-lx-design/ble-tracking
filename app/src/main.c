#include <stdio.h>

#include "blelink.h"
#include "jcl_deskui.h"
#include "jcl_paths.h"
#include "jcl_system.h"
#include "ui.h"

typedef struct {
    jcl_system_t sys;
    char         err[256];
    blelink_t   *ble;
    ui_t        *ui;
} app_t;

static void app_init(void *user) {
    app_t *a = user;
    if (!jcl_system_load_or_create(&a->sys, a->err, sizeof(a->err))) {
        /* Still usable for scanning; adoption/auth will fail. */
        fprintf(stderr, "system: %s\n", a->err);
    }
    a->ble             = blelink_open();
    const char *banner = NULL;
    static char banner_buf[300];
    if (!a->ble) {
        banner = "No Bluetooth LE adapter found (or Bluetooth is off).";
    } else if (a->err[0]) {
        snprintf(banner_buf, sizeof(banner_buf), "System config problem: %s", a->err);
        banner = banner_buf;
    }
    a->ui = ui_create(a->ble, &a->sys, banner);
}

static void app_frame(void *user, double now) { ui_frame(((app_t *)user)->ui, now); }

static void app_shutdown(void *user) {
    app_t *a = user;
    ui_destroy(a->ui);
    blelink_close(a->ble);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    jcl_paths_set_app("bletrack");
    static app_t     app;
    jcl_deskui_cfg_t cfg = {
        .title    = "bletrack",
        .width    = 1100,
        .height   = 720,
        .init     = app_init,
        .frame    = app_frame,
        .shutdown = app_shutdown,
        .user     = &app,
    };
    return jcl_deskui_run(&cfg);
}
