/*
 * OSC connector for jcl-settings (UDP). See jcl_settings_osc.c for the
 * address space. OSC has no authentication: only JCL_SETF_LAN settings can be
 * changed through it.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t port;                  /* 0 = off */
    const char *prefix;             /* address root, e.g. "/bletrack" */
    const char *(*name)(void);      /* device name (to address one device) */
    const char *(*id)(void);        /* device id (same) */
    void (*identify)(int seconds);  /* NULL: /identify ignored */
} jcl_settings_osc_cfg_t;

/* Listen if cfg->port != 0. cfg must stay valid. */
void jcl_settings_osc_start(const jcl_settings_osc_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
