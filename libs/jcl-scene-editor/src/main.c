/*
 * bletrack-scene: 3D editor for scene.json (from floorplan/scan_to_scene.py).
 * Clean up walls / openings / furniture, place calibration and node markers,
 * export floorplan.json for the app.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CIMGUI_DEFINE_ENUMS_AND_STRUCTS
#include "cimgui.h"
#include "cimgui_impl.h"

#include "gl.h"
#include "m3d.h"
#include "objmesh.h"
#include "render.h"
#include "jcl_scene.h"

#define V2(x, y) ((ImVec2_c){ (float)(x), (float)(y) })
#define V4(r, g, b, a) ((ImVec4_c){ (float)(r), (float)(g), (float)(b), (float)(a) })
#define LEFT_W  300
#define RIGHT_W 330
#define UNDO_MAX 200

typedef enum { MODE_SELECT, MODE_ADD_BOX, MODE_ADD_WALL, MODE_ADD_CAL, MODE_ADD_NODE } mode_t_;
typedef enum { DRAG_NONE, DRAG_MOVE, DRAG_END, DRAG_ORBIT, DRAG_PAN } drag_t;

typedef struct {
    scene_t     scene;
    objmesh_t   mesh;
    renderer_t  rend;
    camera_t    cam;
    view_opts_t view;
    sel_t       sel;
    mode_t_     mode;

    char       *undo[UNDO_MAX];
    int         n_undo;
    char       *redo[UNDO_MAX];
    int         n_redo;
    char       *stable;          /* scene state before the edit in progress */
    bool        geo_dirty, file_dirty, mesh_dirty;

    /* dragging */
    drag_t      drag;
    bool        drag_moved;
    float       press_x, press_y;
    float       plane_z;
    v3          g0;
    double      orig[4];
    int         drag_end;
    int         hover_handle;

    /* add wall */
    bool        wall_started;
    v3          wall_p0;

    char        path_in[512];
    char        drop_path[512];
    char        status[256];
    double      status_until;
    GLFWwindow *win;
} ed_t;

static ed_t E;

static void status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(E.status, sizeof(E.status), fmt, ap);
    va_end(ap);
    E.status_until = glfwGetTime() + 5;
}

/* ------------------------------------------------------------------ */
/* Undo                                                                */

static void push(char **stack, int *n, char *s)
{
    if (*n == UNDO_MAX) {
        free(stack[0]);
        memmove(stack, stack + 1, sizeof(char *) * (UNDO_MAX - 1));
        (*n)--;
    }
    stack[(*n)++] = s;
}

static void clear_stack(char **stack, int *n)
{
    for (int i = 0; i < *n; i++) free(stack[i]);
    *n = 0;
}

/* Record the change made since the last commit. */
static void commit(void)
{
    char *now = scene_to_string(&E.scene);
    if (E.stable && strcmp(E.stable, now) == 0) {
        free(now);
        return;
    }
    if (E.stable) push(E.undo, &E.n_undo, E.stable);
    clear_stack(E.redo, &E.n_redo);
    E.stable = now;
    E.geo_dirty = true;
    E.file_dirty = true;
}

static void restore(const char *json)
{
    char path[512];
    memcpy(path, E.scene.path, sizeof(path));
    scene_from_string(&E.scene, json);
    memcpy(E.scene.path, path, sizeof(path));
    free(E.stable);
    E.stable = scene_to_string(&E.scene);
    E.sel.kind = SEL_NONE;
    E.geo_dirty = true;
    E.file_dirty = true;
}

static void undo(void)
{
    if (!E.n_undo) return;
    push(E.redo, &E.n_redo, scene_to_string(&E.scene));
    char *s = E.undo[--E.n_undo];
    restore(s);
    free(s);
}

static void redo(void)
{
    if (!E.n_redo) return;
    push(E.undo, &E.n_undo, scene_to_string(&E.scene));
    char *s = E.redo[--E.n_redo];
    restore(s);
    free(s);
}

/* ------------------------------------------------------------------ */
/* Files                                                               */

static void frame_all(void)
{
    double b[4];
    scene_bounds(&E.scene, b);
    E.cam.target = v3_((float)(b[0] + b[2]) / 2, (float)(b[1] + b[3]) / 2, 0.8f);
    float span = (float)fmax(b[2] - b[0], b[3] - b[1]);
    E.cam.dist = span * 1.2f + 2;
}

static void load_mesh(void)
{
    objmesh_free(&E.mesh);
    E.mesh_dirty = true;
    if (!E.scene.mesh[0]) return;
    char dir[512], path[1024];
    snprintf(dir, sizeof(dir), "%s", E.scene.path);
    char *slash = strrchr(dir, '/'), *bslash = strrchr(dir, '\\');
    if (bslash > slash) slash = bslash;
    if (slash) *slash = '\0'; else snprintf(dir, sizeof(dir), ".");
    snprintf(path, sizeof(path), "%s/%s", dir, E.scene.mesh);
    char err[256];
    if (!objmesh_load(&E.mesh, path, E.scene.has_T ? E.scene.T : NULL, err, sizeof(err))) {
        status("scan overlay: %s", err);
    }
}

static void open_scene(const char *path)
{
    char err[256];
    scene_t s;
    scene_init(&s);
    if (!scene_load(&s, path, err, sizeof(err))) {
        status("%s", err);
        scene_free(&s);
        return;
    }
    scene_free(&E.scene);
    E.scene = s;
    snprintf(E.path_in, sizeof(E.path_in), "%s", path);
    clear_stack(E.undo, &E.n_undo);
    clear_stack(E.redo, &E.n_redo);
    free(E.stable);
    E.stable = scene_to_string(&E.scene);
    E.sel.kind = SEL_NONE;
    E.view.cut = (float)E.scene.ceiling;
    E.geo_dirty = true;
    E.file_dirty = false;
    load_mesh();
    frame_all();
    status("opened %s: %d walls, %d objects, %d markers, scan %d triangles", path, E.scene.n_walls,
           E.scene.n_objs, E.scene.n_marks, E.mesh.n_tri);
}

static void save_scene(void)
{
    char err[256];
    if (!E.scene.path[0]) {
        status("no file name: type a path and Save as");
        return;
    }
    if (scene_save(&E.scene, E.scene.path, err, sizeof(err))) {
        E.file_dirty = false;
        status("saved %s", E.scene.path);
    } else {
        status("%s", err);
    }
}

static void export_floorplan(void)
{
    char out[600], err[256];
    snprintf(out, sizeof(out), "%s", E.scene.path[0] ? E.scene.path : "scene.json");
    char *p = strstr(out, ".scene.json");
    if (p) {
        strcpy(p, ".floorplan.json");
    } else {
        char *dot = strrchr(out, '.');
        if (dot) *dot = '\0';
        strcat(out, ".floorplan.json");
    }
    if (scene_export_floorplan(&E.scene, out, err, sizeof(err))) {
        status("exported %s", out);
    } else {
        status("%s", err);
    }
}

static void on_drop(GLFWwindow *w, int n, const char **paths)
{
    (void)w;
    if (n > 0) snprintf(E.drop_path, sizeof(E.drop_path), "%s", paths[0]);
}

/* ------------------------------------------------------------------ */
/* Viewport interaction                                                */

static bool ray_plane(v3 o, v3 d, float z, v3 *p)
{
    if (fabsf(d.z) < 1e-6f) return false;
    float t = (z - o.z) / d.z;
    if (t < 0) return false;
    *p = v3_add(o, v3_scale(d, t));
    return true;
}

static double snap(double v, bool on)
{
    return on ? round(v / 0.05) * 0.05 : v;
}

/* Snap a point to the nearest wall end within 15 cm (excluding one wall's end). */
static void snap_to_wall_ends(double p[2], int skip_wall, int skip_end)
{
    double best = 0.15 * 0.15;
    double bp[2] = { p[0], p[1] };
    bool found = false;
    for (int i = 0; i < E.scene.n_walls; i++) {
        for (int e = 0; e < 2; e++) {
            if (i == skip_wall && e == skip_end) continue;
            const double *q = e ? E.scene.walls[i].b : E.scene.walls[i].a;
            double d2 = (q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]);
            if (d2 < best) {
                best = d2;
                bp[0] = q[0];
                bp[1] = q[1];
                found = true;
            }
        }
    }
    if (found) {
        p[0] = bp[0];
        p[1] = bp[1];
    }
}

static void begin_move(hit_t *h, v3 o, v3 d)
{
    E.drag = DRAG_MOVE;
    E.drag_moved = false;
    E.plane_z = h->sel.kind == SEL_MARKER ? (float)E.scene.marks[h->sel.index].pos[2] : 0;
    if (!ray_plane(o, d, E.plane_z, &E.g0)) {
        E.drag = DRAG_NONE;
        return;
    }
    if (h->sel.kind == SEL_OBJECT) {
        E.orig[0] = E.scene.objs[h->sel.index].center[0];
        E.orig[1] = E.scene.objs[h->sel.index].center[1];
    } else if (h->sel.kind == SEL_MARKER) {
        E.orig[0] = E.scene.marks[h->sel.index].pos[0];
        E.orig[1] = E.scene.marks[h->sel.index].pos[1];
    } else if (h->sel.kind == SEL_WALL) {
        sc_wall_t *w = &E.scene.walls[h->sel.index];
        E.orig[0] = w->a[0]; E.orig[1] = w->a[1]; E.orig[2] = w->b[0]; E.orig[3] = w->b[1];
    }
}

static void viewport_input(void)
{
    ImGuiIO *io = igGetIO_Nil();
    float mx = io->MousePos.x, my = io->MousePos.y;
    v3 o, d;
    cam_ray(&E.cam, mx, my, &o, &d);
    bool shift = io->KeyShift;

    /* hover handle highlight */
    int hh = -1;
    if (!io->WantCaptureMouse && E.sel.kind == SEL_WALL && E.drag == DRAG_NONE) {
        hit_t h;
        if (pick(&E.scene, &E.view, &E.mesh, o, d, E.sel, false, &h) && h.handle >= 0) hh = h.handle;
    }
    if (hh != E.hover_handle) {
        E.hover_handle = hh;
        E.geo_dirty = true;
    }

    if (!io->WantCaptureMouse) {
        /* camera */
        if (igIsMouseClicked_Bool(ImGuiMouseButton_Right, false)) {
            E.drag = (shift || E.cam.top) ? DRAG_PAN : DRAG_ORBIT;
        }
        if (igIsMouseClicked_Bool(ImGuiMouseButton_Middle, false)) E.drag = DRAG_PAN;
        if (io->MouseWheel != 0) {
            E.cam.dist *= powf(0.88f, io->MouseWheel);
            if (E.cam.dist < 0.5f) E.cam.dist = 0.5f;
            if (E.cam.dist > 200) E.cam.dist = 200;
        }

        if (igIsMouseClicked_Bool(ImGuiMouseButton_Left, false)) {
            E.press_x = mx;
            E.press_y = my;
            hit_t h;
            switch (E.mode) {
            case MODE_SELECT:
                if (pick(&E.scene, &E.view, &E.mesh, o, d, E.sel, false, &h)) {
                    if (h.handle >= 0) {
                        E.drag = DRAG_END;
                        E.drag_end = h.handle;
                        E.drag_moved = false;
                    } else if (h.sel.kind != SEL_NONE) {
                        E.sel = h.sel;
                        E.geo_dirty = true;
                        begin_move(&h, o, d);
                    } else {
                        E.sel.kind = SEL_NONE;
                        E.geo_dirty = true;
                    }
                } else {
                    E.sel.kind = SEL_NONE;
                    E.geo_dirty = true;
                }
                break;
            case MODE_ADD_BOX: {
                v3 p;
                if (ray_plane(o, d, 0, &p)) {
                    sc_object_t *b = scene_add_object(&E.scene);
                    b->center[0] = snap(p.x, shift);
                    b->center[1] = snap(p.y, shift);
                    E.sel.kind = SEL_OBJECT;
                    E.sel.index = E.scene.n_objs - 1;
                    commit();
                    E.mode = MODE_SELECT;
                }
                break;
            }
            case MODE_ADD_CAL:
            case MODE_ADD_NODE:
                if (pick(&E.scene, &E.view, &E.mesh, o, d, E.sel, true, &h)) {
                    sc_marker_t *m = scene_add_marker(&E.scene);
                    v3 p = v3_add(h.p, v3_scale(h.n, 0.02f));
                    m->pos[0] = snap(p.x, shift);
                    m->pos[1] = snap(p.y, shift);
                    m->pos[2] = p.z < 0 ? 0 : p.z;
                    if (E.mode == MODE_ADD_NODE) {
                        snprintf(m->kind, sizeof(m->kind), "node");
                        snprintf(m->id, sizeof(m->id), "node-%d", E.scene.next_id - 1);
                    }
                    E.sel.kind = SEL_MARKER;
                    E.sel.index = E.scene.n_marks - 1;
                    commit();
                    E.mode = MODE_SELECT;
                }
                break;
            case MODE_ADD_WALL: {
                v3 p;
                if (ray_plane(o, d, 0, &p)) {
                    double q[2] = { snap(p.x, shift), snap(p.y, shift) };
                    snap_to_wall_ends(q, -1, -1);
                    if (!E.wall_started) {
                        E.wall_started = true;
                        E.wall_p0 = v3_((float)q[0], (float)q[1], 0);
                    } else {
                        sc_wall_t *w = scene_add_wall(&E.scene);
                        w->a[0] = E.wall_p0.x; w->a[1] = E.wall_p0.y;
                        w->b[0] = q[0]; w->b[1] = q[1];
                        E.sel.kind = SEL_WALL;
                        E.sel.index = E.scene.n_walls - 1;
                        E.wall_started = false;
                        commit();
                        E.mode = MODE_SELECT;
                    }
                }
                break;
            }
            }
        }
    }

    /* dragging */
    if (E.drag == DRAG_ORBIT) {
        E.cam.yaw -= io->MouseDelta.x * 0.4f;
        E.cam.pitch += io->MouseDelta.y * 0.4f;
        if (E.cam.pitch < 5) E.cam.pitch = 5;
        if (E.cam.pitch > 89) E.cam.pitch = 89;
        if (!igIsMouseDown_Nil(ImGuiMouseButton_Right)) E.drag = DRAG_NONE;
    } else if (E.drag == DRAG_PAN) {
        float k = E.cam.dist * 0.0016f;
        float yr = (E.cam.top ? 90 : E.cam.yaw) * 3.14159265f / 180;
        v3 right = E.cam.top ? v3_(1, 0, 0) : v3_(-sinf(yr), cosf(yr), 0);
        v3 fwd = E.cam.top ? v3_(0, 1, 0) : v3_(-cosf(yr), -sinf(yr), 0);
        E.cam.target = v3_add(E.cam.target, v3_scale(right, -io->MouseDelta.x * k));
        E.cam.target = v3_add(E.cam.target, v3_scale(fwd, io->MouseDelta.y * k));
        if (!igIsMouseDown_Nil(ImGuiMouseButton_Right) && !igIsMouseDown_Nil(ImGuiMouseButton_Middle)) {
            E.drag = DRAG_NONE;
        }
    } else if (E.drag == DRAG_MOVE || E.drag == DRAG_END) {
        if (fabsf(mx - E.press_x) + fabsf(my - E.press_y) > 3) E.drag_moved = true;
        v3 g;
        if (E.drag_moved && ray_plane(o, d, E.drag == DRAG_END ? 0 : E.plane_z, &g)) {
            if (E.drag == DRAG_END && E.sel.kind == SEL_WALL) {
                sc_wall_t *w = &E.scene.walls[E.sel.index];
                double *p = E.drag_end ? w->b : w->a;
                p[0] = snap(g.x, shift);
                p[1] = snap(g.y, shift);
                snap_to_wall_ends(p, E.sel.index, E.drag_end);
            } else {
                double dx = g.x - E.g0.x, dy = g.y - E.g0.y;
                if (E.sel.kind == SEL_OBJECT) {
                    E.scene.objs[E.sel.index].center[0] = snap(E.orig[0] + dx, shift);
                    E.scene.objs[E.sel.index].center[1] = snap(E.orig[1] + dy, shift);
                } else if (E.sel.kind == SEL_MARKER) {
                    E.scene.marks[E.sel.index].pos[0] = snap(E.orig[0] + dx, shift);
                    E.scene.marks[E.sel.index].pos[1] = snap(E.orig[1] + dy, shift);
                } else if (E.sel.kind == SEL_WALL) {
                    sc_wall_t *w = &E.scene.walls[E.sel.index];
                    double sx = snap(E.orig[0] + dx, shift) - (E.orig[0] + dx);
                    double sy = snap(E.orig[1] + dy, shift) - (E.orig[1] + dy);
                    w->a[0] = E.orig[0] + dx + sx; w->a[1] = E.orig[1] + dy + sy;
                    w->b[0] = E.orig[2] + dx + sx; w->b[1] = E.orig[3] + dy + sy;
                }
            }
            E.geo_dirty = true;
        }
        if (!igIsMouseDown_Nil(ImGuiMouseButton_Left)) {
            if (E.drag_moved) commit();
            E.drag = DRAG_NONE;
        }
    }
}

static void delete_selection(void)
{
    if (E.sel.kind == SEL_WALL) scene_delete_wall(&E.scene, E.sel.index);
    else if (E.sel.kind == SEL_OBJECT) scene_delete_object(&E.scene, E.sel.index);
    else if (E.sel.kind == SEL_MARKER) scene_delete_marker(&E.scene, E.sel.index);
    else return;
    E.sel.kind = SEL_NONE;
    commit();
}

static void duplicate_selection(void)
{
    if (E.sel.kind == SEL_OBJECT) {
        sc_object_t copy = E.scene.objs[E.sel.index];
        sc_object_t *n = scene_add_object(&E.scene);
        char id[SC_ID];
        memcpy(id, n->id, sizeof(id));
        *n = copy;
        memcpy(n->id, id, sizeof(id));
        n->center[0] += 0.3;
        n->center[1] += 0.3;
        E.sel.index = E.scene.n_objs - 1;
        commit();
    } else if (E.sel.kind == SEL_MARKER) {
        sc_marker_t copy = E.scene.marks[E.sel.index];
        sc_marker_t *n = scene_add_marker(&E.scene);
        char id[SC_ID];
        memcpy(id, n->id, sizeof(id));
        *n = copy;
        memcpy(n->id, id, sizeof(id));
        n->pos[0] += 0.3;
        E.sel.index = E.scene.n_marks - 1;
        commit();
    }
}

static void keyboard(void)
{
    ImGuiIO *io = igGetIO_Nil();
    if (io->WantCaptureKeyboard) return;
    bool ctrl = io->KeyCtrl, shift = io->KeyShift;
    if (ctrl && igIsKeyPressed_Bool(ImGuiKey_Z, false)) { if (shift) redo(); else undo(); }
    if (ctrl && igIsKeyPressed_Bool(ImGuiKey_Y, false)) redo();
    if (ctrl && igIsKeyPressed_Bool(ImGuiKey_S, false)) save_scene();
    if (ctrl && igIsKeyPressed_Bool(ImGuiKey_D, false)) duplicate_selection();
    if (igIsKeyPressed_Bool(ImGuiKey_Delete, false) || igIsKeyPressed_Bool(ImGuiKey_Backspace, false)) delete_selection();
    if (igIsKeyPressed_Bool(ImGuiKey_Escape, false)) {
        if (E.mode != MODE_SELECT) { E.mode = MODE_SELECT; E.wall_started = false; }
        else { E.sel.kind = SEL_NONE; E.geo_dirty = true; }
    }
    if (!ctrl && igIsKeyPressed_Bool(ImGuiKey_F, false)) {
        if (E.sel.kind == SEL_OBJECT) {
            E.cam.target = v3_((float)E.scene.objs[E.sel.index].center[0], (float)E.scene.objs[E.sel.index].center[1], 0.5f);
            E.cam.dist = 4;
        } else {
            frame_all();
        }
    }
    if (!ctrl && igIsKeyPressed_Bool(ImGuiKey_T, false)) E.cam.top = !E.cam.top;
    if (E.sel.kind == SEL_OBJECT && !ctrl) {
        double step = shift ? 1 : 15;
        sc_object_t *b = &E.scene.objs[E.sel.index];
        if (igIsKeyPressed_Bool(ImGuiKey_Q, true)) { b->yaw = fmod(b->yaw + step + 360, 180); commit(); }
        if (igIsKeyPressed_Bool(ImGuiKey_E, true)) { b->yaw = fmod(b->yaw - step + 360, 180); commit(); }
    }
}

/* ------------------------------------------------------------------ */
/* Panels                                                              */

/* After a widget: live preview while editing, one undo step when done. */
#define EDIT(expr) do { if (expr) E.geo_dirty = true; if (igIsItemDeactivatedAfterEdit()) commit(); } while (0)
#define EDIT_NOW(expr) do { if (expr) commit(); } while (0)

static bool input_d(const char *label, double *v, double step)
{
    return igInputDouble(label, v, step, step * 10, "%.3f", 0);
}

static void outliner(void)
{
    char lab[96];
    igSetNextItemOpen(false, ImGuiCond_FirstUseEver);
    if (igCollapsingHeader_TreeNodeFlags("Walls", 0)) {
        for (int i = 0; i < E.scene.n_walls; i++) {
            const sc_wall_t *w = &E.scene.walls[i];
            double L = hypot(w->b[0] - w->a[0], w->b[1] - w->a[1]);
            snprintf(lab, sizeof(lab), "%s  %.2f m%s##w%d", w->id, L, w->n_ops ? "  (openings)" : "", i);
            if (igSelectable_Bool(lab, E.sel.kind == SEL_WALL && E.sel.index == i, 0, V2(0, 0))) {
                E.sel.kind = SEL_WALL; E.sel.index = i; E.geo_dirty = true;
            }
        }
    }
    igSetNextItemOpen(true, ImGuiCond_FirstUseEver);
    if (igCollapsingHeader_TreeNodeFlags("Objects", 0)) {
        for (int i = 0; i < E.scene.n_objs; i++) {
            const sc_object_t *b = &E.scene.objs[i];
            snprintf(lab, sizeof(lab), "%s  %s  %.1fx%.1f##o%d", b->name[0] ? b->name : b->type, b->id, b->size[0],
                     b->size[1], i);
            if (igSelectable_Bool(lab, E.sel.kind == SEL_OBJECT && E.sel.index == i, 0, V2(0, 0))) {
                E.sel.kind = SEL_OBJECT; E.sel.index = i; E.geo_dirty = true;
            }
        }
    }
    igSetNextItemOpen(true, ImGuiCond_FirstUseEver);
    if (igCollapsingHeader_TreeNodeFlags("Markers", 0)) {
        for (int i = 0; i < E.scene.n_marks; i++) {
            const sc_marker_t *m = &E.scene.marks[i];
            snprintf(lab, sizeof(lab), "%s  (%s)##m%d", m->id, m->kind, i);
            if (igSelectable_Bool(lab, E.sel.kind == SEL_MARKER && E.sel.index == i, 0, V2(0, 0))) {
                E.sel.kind = SEL_MARKER; E.sel.index = i; E.geo_dirty = true;
            }
        }
    }
}

static void mode_button(const char *label, mode_t_ m, const char *tip)
{
    bool on = E.mode == m;
    if (on) igPushStyleColor_Vec4(ImGuiCol_Button, V4(0.26, 0.55, 0.90, 1));
    if (igButton(label, V2(0, 0))) {
        E.mode = on ? MODE_SELECT : m;
        E.wall_started = false;
    }
    if (on) igPopStyleColor(1);
    if (igIsItemHovered(0)) igSetTooltip("%s", tip);
}

static void left_panel(float h)
{
    igSetNextWindowPos(V2(0, 0), ImGuiCond_Always, V2(0, 0));
    igSetNextWindowSize(V2(LEFT_W, h), ImGuiCond_Always);
    igBegin("Scene", NULL, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);

    igSeparatorText("File");
    igSetNextItemWidth(-1);
    igInputTextWithHint("##path", "path to .scene.json (or drop a file)", E.path_in, sizeof(E.path_in), 0, NULL, NULL);
    if (igButton("Open", V2(0, 0)) && E.path_in[0]) open_scene(E.path_in);
    igSameLine(0, -1);
    igBeginDisabled(!E.scene.path[0]);
    if (igButton("Save", V2(0, 0))) save_scene();
    igEndDisabled();
    igSameLine(0, -1);
    if (igButton("Save as", V2(0, 0)) && E.path_in[0]) {
        snprintf(E.scene.path, sizeof(E.scene.path), "%s", E.path_in);
        save_scene();
    }
    igSameLine(0, -1);
    if (igButton("Export plan", V2(0, 0))) export_floorplan();
    if (igIsItemHovered(0)) igSetTooltip("Write <name>.floorplan.json for the bletrack app");
    igTextDisabled("%s%s", E.scene.path[0] ? E.scene.path : "(no file)", E.file_dirty ? " *" : "");

    igSeparatorText("Tools");
    mode_button("Select", MODE_SELECT, "Click to select; drag to move (Shift: snap 5 cm)");
    igSameLine(0, -1);
    mode_button("+Box", MODE_ADD_BOX, "Click the floor to add a box");
    igSameLine(0, -1);
    mode_button("+Wall", MODE_ADD_WALL, "Click two points on the floor (ends snap to walls)");
    mode_button("+Calibration", MODE_ADD_CAL, "Click any surface (scan included) to add a calibration point");
    igSameLine(0, -1);
    mode_button("+Node", MODE_ADD_NODE, "Click any surface to mark a node position");
    igBeginDisabled(!E.n_undo);
    if (igButton("Undo", V2(0, 0))) undo();
    igEndDisabled();
    igSameLine(0, -1);
    igBeginDisabled(!E.n_redo);
    if (igButton("Redo", V2(0, 0))) redo();
    igEndDisabled();

    igSeparatorText("View");
    if (igSliderFloat("Wall cut", &E.view.cut, 0.1f, (float)E.scene.ceiling, "%.2f m", 0)) E.geo_dirty = true;
    if (igIsItemHovered(0)) igSetTooltip("Cut walls at this height to see inside");
    igBeginDisabled(!E.mesh.n_tri);
    igCheckbox("Scan overlay", &E.view.show_mesh);
    igSameLine(0, -1);
    igSetNextItemWidth(-1);
    igSliderFloat("##alpha", &E.view.mesh_alpha, 0.05f, 1, "%.2f", 0);
    igEndDisabled();
    if (igCheckbox("Objects", &E.view.show_objects)) E.geo_dirty = true;
    igSameLine(0, -1);
    if (igCheckbox("Markers", &E.view.show_markers)) E.geo_dirty = true;
    igSameLine(0, -1);
    igCheckbox("Top view", &E.cam.top);
    if (igButton("Frame all (F)", V2(0, 0))) frame_all();

    igSeparatorText("Outliner");
    if (igBeginChild_Str("outl", V2(0, 0), 0, 0)) outliner();
    igEndChild();
    igEnd();
}

static void props_wall(sc_wall_t *w)
{
    igText("Wall %s", w->id);
    double L = hypot(w->b[0] - w->a[0], w->b[1] - w->a[1]);
    igTextDisabled("length %.3f m", L);
    EDIT(igInputScalarN("A", ImGuiDataType_Double, w->a, 2, NULL, NULL, "%.3f", 0));
    EDIT(igInputScalarN("B", ImGuiDataType_Double, w->b, 2, NULL, NULL, "%.3f", 0));
    EDIT(input_d("Thickness", &w->thickness, 0.01));
    EDIT(input_d("Height", &w->height, 0.05));
    int mat = 0;
    for (int i = 0; i < SC_N_MATERIALS; i++) if (strcmp(SC_MATERIALS[i], w->material) == 0) mat = i;
    if (igCombo_Str_arr("Material", &mat, SC_MATERIALS, SC_N_MATERIALS, -1)) {
        snprintf(w->material, sizeof(w->material), "%s", SC_MATERIALS[mat]);
        commit();
    }
    igSeparatorText("Openings");
    static const char *kinds[] = { "door", "window", "opening" };
    for (int k = 0; k < w->n_ops; k++) {
        sc_opening_t *op = &w->ops[k];
        igPushID_Int(k);
        int t = strcmp(op->type, "window") == 0 ? 1 : strcmp(op->type, "opening") == 0 ? 2 : 0;
        igSetNextItemWidth(110);
        if (igCombo_Str_arr("##type", &t, kinds, 3, -1)) {
            snprintf(op->type, sizeof(op->type), "%s", kinds[t]);
            commit();
        }
        igSameLine(0, -1);
        if (igSmallButton("Remove")) {
            scene_wall_delete_opening(w, k);
            commit();
            igPopID();
            break;
        }
        double ft[2] = { op->from, op->to }, bt[2] = { op->bottom, op->top };
        if (igInputScalarN("From / to", ImGuiDataType_Double, ft, 2, NULL, NULL, "%.2f", 0)) {
            op->from = ft[0]; op->to = ft[1]; E.geo_dirty = true;
        }
        if (igIsItemDeactivatedAfterEdit()) commit();
        if (igInputScalarN("Bottom / top", ImGuiDataType_Double, bt, 2, NULL, NULL, "%.2f", 0)) {
            op->bottom = bt[0]; op->top = bt[1]; E.geo_dirty = true;
        }
        if (igIsItemDeactivatedAfterEdit()) commit();
        igPopID();
    }
    if (igButton("+ Door", V2(0, 0))) {
        double c = L / 2;
        scene_wall_add_opening(w, "door", c - 0.4, c + 0.4);
        commit();
    }
    igSameLine(0, -1);
    if (igButton("+ Window", V2(0, 0))) {
        double c = L / 2;
        scene_wall_add_opening(w, "window", c - 0.6, c + 0.6);
        commit();
    }
    igSameLine(0, -1);
    if (igButton("Flip", V2(0, 0))) {
        double t0 = w->a[0], t1 = w->a[1];
        w->a[0] = w->b[0]; w->a[1] = w->b[1]; w->b[0] = t0; w->b[1] = t1;
        for (int k = 0; k < w->n_ops; k++) {
            double f = w->ops[k].from;
            w->ops[k].from = L - w->ops[k].to;
            w->ops[k].to = L - f;
        }
        commit();
    }
}

static void props_object(sc_object_t *b)
{
    igText("Object %s", b->id);
    int t = SC_N_OBJECT_TYPES - 1;
    for (int i = 0; i < SC_N_OBJECT_TYPES; i++) if (strcmp(SC_OBJECT_TYPES[i], b->type) == 0) t = i;
    if (igCombo_Str_arr("Type", &t, SC_OBJECT_TYPES, SC_N_OBJECT_TYPES, -1)) {
        snprintf(b->type, sizeof(b->type), "%s", SC_OBJECT_TYPES[t]);
        commit();
    }
    EDIT(igInputText("Name", b->name, sizeof(b->name), 0, NULL, NULL));
    int shape = b->shape;
    static const char *shapes[] = { "box", "cylinder" };
    if (igCombo_Str_arr("Shape", &shape, shapes, 2, -1)) {
        b->shape = (sc_shape_t)shape;
        commit();
    }
    EDIT(igInputScalarN("Position", ImGuiDataType_Double, b->center, 2, NULL, NULL, "%.3f", 0));
    double base = b->center[2] - b->size[2] / 2;
    if (input_d("Base height", &base, 0.05)) {
        b->center[2] = base + b->size[2] / 2;
        E.geo_dirty = true;
    }
    if (igIsItemDeactivatedAfterEdit()) commit();
    double sz[3] = { b->size[0], b->size[1], b->size[2] };
    if (igInputScalarN(b->shape == SC_CYLINDER ? "Diam / - / height" : "Width / depth / height",
                       ImGuiDataType_Double, sz, 3, NULL, NULL, "%.3f", 0)) {
        double base2 = b->center[2] - b->size[2] / 2;
        for (int k = 0; k < 3; k++) b->size[k] = sz[k] < 0.02 ? 0.02 : sz[k];
        if (b->shape == SC_CYLINDER) b->size[1] = b->size[0];
        b->center[2] = base2 + b->size[2] / 2;
        E.geo_dirty = true;
    }
    if (igIsItemDeactivatedAfterEdit()) commit();
    if (b->shape == SC_BOX) {
        float yaw = (float)b->yaw;
        if (igSliderFloat("Yaw", &yaw, 0, 180, "%.1f deg", 0)) {
            b->yaw = yaw;
            E.geo_dirty = true;
        }
        if (igIsItemDeactivatedAfterEdit()) commit();
        igTextDisabled("Q / E rotate 15 deg (Shift: 1 deg)");
    }
}

static void props_marker(sc_marker_t *m)
{
    igText("Marker");
    EDIT(igInputText("Id", m->id, sizeof(m->id), 0, NULL, NULL));
    if (igIsItemHovered(0)) igSetTooltip("Calibration point id, or the node's name / id for node markers");
    int k = strcmp(m->kind, "node") == 0;
    static const char *kinds[] = { "calibration", "node" };
    if (igCombo_Str_arr("Kind", &k, kinds, 2, -1)) {
        snprintf(m->kind, sizeof(m->kind), "%s", kinds[k]);
        commit();
    }
    EDIT(igInputScalarN("Position", ImGuiDataType_Double, m->pos, 3, NULL, NULL, "%.3f", 0));
}

static void right_panel(float w, float h)
{
    igSetNextWindowPos(V2(w - RIGHT_W, 0), ImGuiCond_Always, V2(0, 0));
    igSetNextWindowSize(V2(RIGHT_W, h), ImGuiCond_Always);
    igBegin("Properties", NULL, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    if (E.sel.kind == SEL_WALL && E.sel.index < E.scene.n_walls) props_wall(&E.scene.walls[E.sel.index]);
    else if (E.sel.kind == SEL_OBJECT && E.sel.index < E.scene.n_objs) props_object(&E.scene.objs[E.sel.index]);
    else if (E.sel.kind == SEL_MARKER && E.sel.index < E.scene.n_marks) props_marker(&E.scene.marks[E.sel.index]);
    else {
        igTextDisabled("Nothing selected.");
        igSpacing();
        if (input_d("Ceiling height", &E.scene.ceiling, 0.05)) E.geo_dirty = true;
        if (igIsItemDeactivatedAfterEdit()) commit();
    }
    if (E.sel.kind != SEL_NONE) {
        igSpacing();
        if (E.sel.kind != SEL_WALL && igButton("Duplicate (Ctrl+D)", V2(0, 0))) duplicate_selection();
        if (E.sel.kind != SEL_WALL) igSameLine(0, -1);
        igPushStyleColor_Vec4(ImGuiCol_Button, V4(0.55, 0.15, 0.15, 1));
        if (igButton("Delete (Del)", V2(0, 0))) delete_selection();
        igPopStyleColor(1);
    }

    igSeparatorText("Controls");
    igTextDisabled("Right drag: orbit   Shift+right / middle: pan");
    igTextDisabled("Wheel: zoom   T: top view   F: frame");
    igTextDisabled("Left click: select   drag: move");
    igTextDisabled("Shift while dragging: snap to 5 cm");
    igTextDisabled("Ctrl+Z / Ctrl+Y: undo / redo   Ctrl+S: save");
    igEnd();
}

static void labels(void)
{
    ImDrawList *dl = igGetBackgroundDrawList_Nil();
    char buf[64];
    if (E.view.show_markers) {
        for (int i = 0; i < E.scene.n_marks; i++) {
            const sc_marker_t *m = &E.scene.marks[i];
            float x, y;
            if (cam_project(&E.cam, v3_((float)m->pos[0], (float)m->pos[1], (float)m->pos[2] + 0.15f), &x, &y)) {
                ImDrawList_AddText_Vec2(dl, V2(x + 6, y - 8), 0xffffffff, m->id, NULL);
            }
        }
    }
    if (E.sel.kind == SEL_OBJECT && E.sel.index < E.scene.n_objs) {
        const sc_object_t *b = &E.scene.objs[E.sel.index];
        float x, y;
        if (cam_project(&E.cam, v3_((float)b->center[0], (float)b->center[1], (float)(b->center[2] + b->size[2] / 2) + 0.1f), &x, &y)) {
            snprintf(buf, sizeof(buf), "%s %.2f x %.2f x %.2f", b->type, b->size[0], b->size[1], b->size[2]);
            ImDrawList_AddText_Vec2(dl, V2(x, y - 16), 0xff40d8ff, buf, NULL);
        }
    }
    if (E.mode == MODE_ADD_WALL && E.wall_started) {
        ImGuiIO *io = igGetIO_Nil();
        float x, y;
        if (cam_project(&E.cam, E.wall_p0, &x, &y)) {
            ImDrawList_AddLine(dl, V2(x, y), io->MousePos, 0xff40d8ff, 2, 0);
        }
    }
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    glfwWindowHint(GLFW_SAMPLES, 4);
    float scale = ImGui_ImplGlfw_GetContentScaleForMonitor(glfwGetPrimaryMonitor());
    E.win = glfwCreateWindow((int)(1400 * scale), (int)(850 * scale), "bletrack scene", NULL, NULL);
    if (!E.win) return 1;
    glfwMakeContextCurrent(E.win);
    glfwSwapInterval(1);
    if (!gl_load()) return 1;
    glfwSetDropCallback(E.win, on_drop);

    igCreateContext(NULL);
    ImGuiIO *io = igGetIO_Nil();
    io->IniFilename = NULL;
    igStyleColorsDark(NULL);
    ImGuiStyle *st = igGetStyle();
    ImGuiStyle_ScaleAllSizes(st, scale);
    st->FontScaleDpi = scale;
    ImGui_ImplGlfw_InitForOpenGL(E.win, true);
    ImGui_ImplOpenGL3_Init("#version 150");

    scene_init(&E.scene);
    rend_init(&E.rend);
    E.cam.yaw = -60;
    E.cam.pitch = 50;
    E.cam.dist = 12;
    E.view.cut = 2.5f;
    E.view.mesh_alpha = 0.35f;
    E.view.show_objects = true;
    E.view.show_markers = true;
    E.hover_handle = -1;
    E.stable = scene_to_string(&E.scene);
    if (argc > 1) open_scene(argv[1]);

    while (!glfwWindowShouldClose(E.win)) {
        glfwPollEvents();
        if (E.drop_path[0]) {
            open_scene(E.drop_path);
            E.drop_path[0] = '\0';
        }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        igNewFrame();

        int ww, wh, fw, fh;
        glfwGetWindowSize(E.win, &ww, &wh);
        glfwGetFramebufferSize(E.win, &fw, &fh);
        E.cam.px_scale = ww > 0 ? (float)fw / ww : 1;
        E.cam.fb_h = fh;
        E.cam.vx = (int)(LEFT_W * E.cam.px_scale);
        E.cam.vy = 0;
        E.cam.vw = fw - (int)((LEFT_W + RIGHT_W) * E.cam.px_scale);
        E.cam.vh = fh;
        if (E.cam.vw < 10) E.cam.vw = 10;
        cam_update(&E.cam);

        left_panel((float)wh);
        right_panel((float)ww, (float)wh);
        viewport_input();
        keyboard();
        labels();
        if (glfwGetTime() < E.status_until) {
            ImDrawList *dl = igGetBackgroundDrawList_Nil();
            ImDrawList_AddText_Vec2(dl, V2(LEFT_W + 10, wh - 24), 0xffa0e0ff, E.status, NULL);
        }
        char title[600];
        snprintf(title, sizeof(title), "bletrack scene - %s%s", E.scene.path[0] ? E.scene.path : "untitled",
                 E.file_dirty ? " *" : "");
        glfwSetWindowTitle(E.win, title);

        if (E.mesh_dirty) {
            rend_set_mesh(&E.rend, &E.mesh);
            E.mesh_dirty = false;
            if (E.mesh.n_tri) E.view.show_mesh = false;
        }
        if (E.geo_dirty) {
            rend_build(&E.rend, &E.scene, &E.view, E.sel, E.hover_handle);
            E.geo_dirty = false;
        }

        igRender();
        glViewport(0, 0, fw, fh);
        glClearColor(0.09f, 0.09f, 0.10f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        rend_draw(&E.rend, &E.cam, &E.view);
        glViewport(0, 0, fw, fh);
        ImGui_ImplOpenGL3_RenderDrawData(igGetDrawData());
        glfwSwapBuffers(E.win);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    igDestroyContext(NULL);
    glfwDestroyWindow(E.win);
    glfwTerminate();
    return 0;
}
