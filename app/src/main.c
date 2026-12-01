#include <stdio.h>

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#include "cimgui.h"
#include "cimgui_impl.h"

#include <GLFW/glfw3.h> /* also includes the system GL header */

#include "blelink.h"
#include "system.h"
#include "ui.h"

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    if (!glfwInit()) {
        fprintf(stderr, "glfwInit failed\n");
        return 1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
#ifdef __APPLE__
    const char *glsl = "#version 150";
#else
    const char *glsl = "#version 130";
#endif

    float scale = ImGui_ImplGlfw_GetContentScaleForMonitor(glfwGetPrimaryMonitor());
    GLFWwindow *win = glfwCreateWindow((int)(1100 * scale), (int)(720 * scale), "bletrack", NULL, NULL);
    if (!win) {
        fprintf(stderr, "window creation failed\n");
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);

    igCreateContext(NULL);
    ImGuiIO *io = igGetIO_Nil();
    io->ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io->IniFilename = NULL;
    igStyleColorsDark(NULL);
    ImGuiStyle *style = igGetStyle();
    ImGuiStyle_ScaleAllSizes(style, scale);
    style->FontScaleDpi = scale;
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init(glsl);

    static bt_system_t sys;
    char err[256] = "";
    if (!system_load_or_create(&sys, err, sizeof(err))) {
        /* Still usable for scanning; adoption/auth will fail. */
        fprintf(stderr, "system: %s\n", err);
    }
    blelink_t *ble = blelink_open();
    const char *banner = NULL;
    char banner_buf[300];
    if (!ble) {
        banner = "No Bluetooth LE adapter found (or Bluetooth is off).";
    } else if (err[0]) {
        snprintf(banner_buf, sizeof(banner_buf), "System config problem: %s", err);
        banner = banner_buf;
    }
    ui_t *ui = ui_create(ble, &sys, banner);

    while (!glfwWindowShouldClose(win)) {
        glfwPollEvents();
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        igNewFrame();

        ui_frame(ui, glfwGetTime());

        igRender();
        int w, h;
        glfwGetFramebufferSize(win, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.1f, 0.1f, 0.12f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(igGetDrawData());
        glfwSwapBuffers(win);
    }

    ui_destroy(ui);
    blelink_close(ble);
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    igDestroyContext(NULL);
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
