#pragma once

#include <stdbool.h>

#include "gl.h"
#include "m3d.h"
#include "objmesh.h"
#include "jcl_scene.h"

typedef struct {
    float yaw, pitch, dist;   /* orbit, degrees / m */
    v3    target;
    bool  top;                /* orthographic top view */
    int   vx, vy, vw, vh;     /* viewport in framebuffer pixels (origin bottom-left) */
    int   fb_h;
    float px_scale;           /* framebuffer px per window coordinate */
    m4    view, proj, vp, inv_vp;
} camera_t;

void cam_update(camera_t *c);
/* Mouse position in window coordinates (origin top-left) -> world ray. */
void cam_ray(const camera_t *c, float mx, float my, v3 *o, v3 *d);
/* World -> window coordinates; false if behind the camera. */
bool cam_project(const camera_t *c, v3 p, float *sx, float *sy);

typedef enum { SEL_NONE = 0, SEL_WALL, SEL_OBJECT, SEL_MARKER } sel_kind_t;

typedef struct {
    sel_kind_t kind;
    int        index;
} sel_t;

typedef struct {
    float cut;           /* wall cutaway height */
    bool  show_mesh;
    float mesh_alpha;
    bool  show_objects;
    bool  show_markers;
} view_opts_t;

typedef struct {
    GLuint    prog;
    GLint     u_mvp, u_light, u_lit, u_tint;
    glbatch_t solid, glass, lines, overlay, mesh;
} renderer_t;

void rend_init(renderer_t *r);
void rend_build(renderer_t *r, const scene_t *s, const view_opts_t *o, sel_t sel, int hover_handle);
void rend_set_mesh(renderer_t *r, const objmesh_t *m);
void rend_draw(renderer_t *r, const camera_t *c, const view_opts_t *o);

typedef struct {
    sel_t sel;
    int   handle;   /* wall end 0 / 1, or -1 */
    float t;
    v3    p, n;
    bool  floor;    /* hit the floor plane */
    bool  mesh;     /* hit the scan mesh */
} hit_t;

/*
 * Ray pick. With surfaces=true (marker placement) any surface counts,
 * including the floor and the scan mesh. Wall end handles of the selected wall
 * are tested first.
 */
bool pick(const scene_t *s, const view_opts_t *o, const objmesh_t *mesh, v3 ro, v3 rd, sel_t selected,
          bool surfaces, hit_t *out);

/* Height actually drawn for a wall (cutaway). */
float wall_draw_height(const sc_wall_t *w, const view_opts_t *o);

void type_color(const char *type, float out[4]);
