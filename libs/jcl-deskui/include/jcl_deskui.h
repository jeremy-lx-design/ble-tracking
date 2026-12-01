/*
 * jcl-deskui: desktop UI bootstrap on Dear ImGui (cimgui) + GLFW + OpenGL 3:
 * a DPI-aware window, dark style, and a frame loop. Plus a few widgets
 * shared by jcl apps.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *title;
    int width, height;              /* logical size, scaled by the monitor's content scale */
    void (*init)(void *user);       /* after the window and ImGui exist */
    void (*frame)(void *user, double now); /* between NewFrame and Render */
    void (*shutdown)(void *user);   /* before ImGui and the window go away */
    void *user;
} jcl_deskui_cfg_t;

/* Run until the window is closed. Returns a process exit code. */
int jcl_deskui_run(const jcl_deskui_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
