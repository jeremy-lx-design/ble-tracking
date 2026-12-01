#include "render.h"

#include <float.h>
#include <math.h>
#include <string.h>

#define DEG(x) ((float)(x) * 3.14159265f / 180.0f)

/* ------------------------------------------------------------------ */
/* Camera                                                              */

void cam_update(camera_t *c)
{
    float aspect = c->vh > 0 ? (float)c->vw / (float)c->vh : 1;
    if (c->top) {
        v3 eye = v3_add(c->target, v3_(0, 0, 50));
        c->view = m4_lookat(eye, c->target, v3_(0, 1, 0));
        float h = c->dist * 0.6f;
        c->proj = m4_ortho(-h * aspect, h * aspect, -h, h, 0.1f, 200);
    } else {
        float cp = cosf(DEG(c->pitch)), sp = sinf(DEG(c->pitch));
        v3 dir = v3_(cosf(DEG(c->yaw)) * cp, sinf(DEG(c->yaw)) * cp, sp);
        v3 eye = v3_add(c->target, v3_scale(dir, c->dist));
        c->view = m4_lookat(eye, c->target, v3_(0, 0, 1));
        c->proj = m4_perspective(DEG(45), aspect, 0.05f, 300);
    }
    c->vp = m4_mul(c->proj, c->view);
    c->inv_vp = m4_inverse(c->vp);
}

static void win_to_ndc(const camera_t *c, float mx, float my, float *nx, float *ny)
{
    float fx = mx * c->px_scale, fy = c->fb_h - my * c->px_scale;
    *nx = (fx - c->vx) / c->vw * 2 - 1;
    *ny = (fy - c->vy) / c->vh * 2 - 1;
}

void cam_ray(const camera_t *c, float mx, float my, v3 *o, v3 *d)
{
    float nx, ny;
    win_to_ndc(c, mx, my, &nx, &ny);
    float a[4] = { nx, ny, -1, 1 }, b[4] = { nx, ny, 1, 1 }, pa[4], pb[4];
    m4_apply(c->inv_vp, a, pa);
    m4_apply(c->inv_vp, b, pb);
    v3 p0 = v3_(pa[0] / pa[3], pa[1] / pa[3], pa[2] / pa[3]);
    v3 p1 = v3_(pb[0] / pb[3], pb[1] / pb[3], pb[2] / pb[3]);
    *o = p0;
    *d = v3_norm(v3_sub(p1, p0));
}

bool cam_project(const camera_t *c, v3 p, float *sx, float *sy)
{
    float in[4] = { p.x, p.y, p.z, 1 }, out[4];
    m4_apply(c->vp, in, out);
    if (out[3] <= 1e-6f) return false;
    float nx = out[0] / out[3], ny = out[1] / out[3];
    float fx = c->vx + (nx + 1) / 2 * c->vw;
    float fy = c->vy + (ny + 1) / 2 * c->vh;
    *sx = fx / c->px_scale;
    *sy = (c->fb_h - fy) / c->px_scale;
    return true;
}

/* ------------------------------------------------------------------ */
/* Geometry                                                            */

static const char *VS =
    "#version 150\n"
    "in vec3 aPos; in vec3 aNormal; in vec4 aColor;\n"
    "uniform mat4 uMVP;\n"
    "out vec3 vN; out vec4 vC;\n"
    "void main() { gl_Position = uMVP * vec4(aPos, 1.0); vN = aNormal; vC = aColor; }\n";

static const char *FS =
    "#version 150\n"
    "in vec3 vN; in vec4 vC;\n"
    "uniform vec3 uLight; uniform float uLit; uniform vec4 uTint;\n"
    "out vec4 oColor;\n"
    "void main() {\n"
    "  vec3 n = normalize(vN);\n"
    "  float d = max(dot(n, uLight), 0.0);\n"
    "  float hemi = 0.5 + 0.5 * n.z;\n"
    "  vec3 lit = vC.rgb * (0.38 + 0.22 * hemi + 0.55 * d);\n"
    "  oColor = vec4(mix(vC.rgb, lit, uLit), vC.a) * uTint;\n"
    "}\n";

void type_color(const char *t, float c[4])
{
    static const struct { const char *t; float r, g, b; } tab[] = {
        { "bed", 0.48f, 0.65f, 0.85f },    { "sofa", 0.85f, 0.60f, 0.48f },  { "table", 0.78f, 0.69f, 0.42f },
        { "desk", 0.72f, 0.62f, 0.40f },   { "chair", 0.60f, 0.78f, 0.48f }, { "cabinet", 0.63f, 0.54f, 0.78f },
        { "shelf", 0.70f, 0.58f, 0.70f },  { "counter", 0.54f, 0.78f, 0.75f }, { "appliance", 0.78f, 0.54f, 0.66f },
        { "tv", 0.30f, 0.32f, 0.38f },     { "plant", 0.40f, 0.70f, 0.40f }, { "round", 0.85f, 0.82f, 0.48f },
    };
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        if (strcmp(tab[i].t, t) == 0) {
            c[0] = tab[i].r; c[1] = tab[i].g; c[2] = tab[i].b; c[3] = 1;
            return;
        }
    }
    c[0] = c[1] = c[2] = 0.66f;
    c[3] = 1;
}

static void quad(glbatch_t *b, v3 p0, v3 p1, v3 p2, v3 p3, v3 n, const float c[4])
{
    float N[3] = { n.x, n.y, n.z };
    v3 q[6] = { p0, p1, p2, p0, p2, p3 };
    for (int i = 0; i < 6; i++) {
        float P[3] = { q[i].x, q[i].y, q[i].z };
        gl_batch_vertex(b, P, N, c);
    }
}

/* Oriented box: center (x, y), z range [z0, z1], half extents hx (along yaw), hy. */
static void box(glbatch_t *b, float cx, float cy, float z0, float z1, float hx, float hy, float yaw_deg,
                const float side[4], const float top[4])
{
    float cs = cosf(DEG(yaw_deg)), sn = sinf(DEG(yaw_deg));
    v3 ex = v3_(cs, sn, 0), ey = v3_(-sn, cs, 0), c = v3_(cx, cy, 0);
    v3 p[8];
    for (int i = 0; i < 8; i++) {
        float sx = (i & 1) ? hx : -hx, sy = (i & 2) ? hy : -hy, z = (i & 4) ? z1 : z0;
        p[i] = v3_add(v3_add(c, v3_add(v3_scale(ex, sx), v3_scale(ey, sy))), v3_(0, 0, z));
    }
    quad(b, p[4], p[5], p[7], p[6], v3_(0, 0, 1), top);
    quad(b, p[0], p[2], p[3], p[1], v3_(0, 0, -1), side);
    quad(b, p[0], p[1], p[5], p[4], v3_scale(ey, -1), side);
    quad(b, p[2], p[6], p[7], p[3], ey, side);
    quad(b, p[0], p[4], p[6], p[2], v3_scale(ex, -1), side);
    quad(b, p[1], p[3], p[7], p[5], ex, side);
}

static void box_edges(glbatch_t *b, float cx, float cy, float z0, float z1, float hx, float hy, float yaw_deg,
                      const float col[4])
{
    float cs = cosf(DEG(yaw_deg)), sn = sinf(DEG(yaw_deg));
    v3 ex = v3_(cs, sn, 0), ey = v3_(-sn, cs, 0), c = v3_(cx, cy, 0);
    v3 p[8];
    for (int i = 0; i < 8; i++) {
        float sx = (i & 1) ? hx : -hx, sy = (i & 2) ? hy : -hy, z = (i & 4) ? z1 : z0;
        p[i] = v3_add(v3_add(c, v3_add(v3_scale(ex, sx), v3_scale(ey, sy))), v3_(0, 0, z));
    }
    static const int e[12][2] = { { 0, 1 }, { 1, 3 }, { 3, 2 }, { 2, 0 }, { 4, 5 }, { 5, 7 },
                                  { 7, 6 }, { 6, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    float N[3] = { 0, 0, 1 };
    for (int i = 0; i < 12; i++) {
        float a[3] = { p[e[i][0]].x, p[e[i][0]].y, p[e[i][0]].z };
        float bb[3] = { p[e[i][1]].x, p[e[i][1]].y, p[e[i][1]].z };
        gl_batch_vertex(b, a, N, col);
        gl_batch_vertex(b, bb, N, col);
    }
}

static void cylinder(glbatch_t *b, float cx, float cy, float z0, float z1, float r, const float side[4],
                     const float top[4])
{
    const int n = 28;
    for (int i = 0; i < n; i++) {
        float a0 = 2 * 3.14159265f * i / n, a1 = 2 * 3.14159265f * (i + 1) / n;
        v3 d0 = v3_(cosf(a0), sinf(a0), 0), d1 = v3_(cosf(a1), sinf(a1), 0);
        v3 p0 = v3_(cx + d0.x * r, cy + d0.y * r, z0), p1 = v3_(cx + d1.x * r, cy + d1.y * r, z0);
        v3 p2 = v3_(p1.x, p1.y, z1), p3 = v3_(p0.x, p0.y, z1);
        float N0[3] = { d0.x, d0.y, 0 }, N1[3] = { d1.x, d1.y, 0 };
        float P0[3] = { p0.x, p0.y, p0.z }, P1[3] = { p1.x, p1.y, p1.z };
        float P2[3] = { p2.x, p2.y, p2.z }, P3[3] = { p3.x, p3.y, p3.z };
        gl_batch_vertex(b, P0, N0, side); gl_batch_vertex(b, P1, N1, side); gl_batch_vertex(b, P2, N1, side);
        gl_batch_vertex(b, P0, N0, side); gl_batch_vertex(b, P2, N1, side); gl_batch_vertex(b, P3, N0, side);
        float C[3] = { cx, cy, z1 }, U[3] = { 0, 0, 1 };
        gl_batch_vertex(b, C, U, top); gl_batch_vertex(b, P3, U, top); gl_batch_vertex(b, P2, U, top);
    }
}

static void diamond(glbatch_t *b, v3 c, float s, const float col[4])
{
    v3 p[6] = { v3_add(c, v3_(s, 0, 0)), v3_add(c, v3_(0, s, 0)), v3_add(c, v3_(-s, 0, 0)),
                v3_add(c, v3_(0, -s, 0)), v3_add(c, v3_(0, 0, s * 1.4f)), v3_add(c, v3_(0, 0, -s * 1.4f)) };
    for (int i = 0; i < 4; i++) {
        v3 a = p[i], bb = p[(i + 1) % 4];
        for (int k = 4; k < 6; k++) {
            v3 n = v3_norm(v3_cross(v3_sub(bb, a), v3_sub(p[k], a)));
            if (k == 5) n = v3_scale(n, -1);
            float N[3] = { n.x, n.y, n.z };
            float A[3] = { a.x, a.y, a.z }, B[3] = { bb.x, bb.y, bb.z }, K[3] = { p[k].x, p[k].y, p[k].z };
            gl_batch_vertex(b, A, N, col); gl_batch_vertex(b, B, N, col); gl_batch_vertex(b, K, N, col);
        }
    }
}

static void line(glbatch_t *b, v3 a, v3 c, const float col[4])
{
    float N[3] = { 0, 0, 1 }, A[3] = { a.x, a.y, a.z }, C[3] = { c.x, c.y, c.z };
    gl_batch_vertex(b, A, N, col);
    gl_batch_vertex(b, C, N, col);
}

float wall_draw_height(const sc_wall_t *w, const view_opts_t *o)
{
    return (float)(w->height < o->cut ? w->height : o->cut);
}

static void wall_geometry(renderer_t *r, const sc_wall_t *w, const view_opts_t *o, bool selected)
{
    double dx = w->b[0] - w->a[0], dy = w->b[1] - w->a[1];
    double L = sqrt(dx * dx + dy * dy);
    if (L < 1e-4) return;
    float yaw = (float)(atan2(dy, dx) * 180 / 3.14159265);
    float ex = (float)(dx / L), ey = (float)(dy / L);
    float H = wall_draw_height(w, o), ht = (float)w->thickness / 2;
    float side[4] = { 0.88f, 0.87f, 0.84f, 1 };
    float top[4] = { 0.30f, 0.30f, 0.33f, 1 };
    if (strcmp(w->material, "concrete") == 0 || strcmp(w->material, "brick") == 0) {
        side[0] = 0.80f; side[1] = 0.79f; side[2] = 0.77f;
    } else if (strcmp(w->material, "wood") == 0) {
        side[0] = 0.80f; side[1] = 0.68f; side[2] = 0.52f;
    }
    if (selected) {
        side[0] = 1.0f; side[1] = 0.86f; side[2] = 0.45f;
        top[0] = 0.85f; top[1] = 0.65f; top[2] = 0.20f;
    }
    float glass[4] = { 0.55f, 0.75f, 0.95f, 0.35f };

#define PIECE(t0, t1, z0, z1)                                                                  \
    do {                                                                                       \
        float a_ = (float)(t0), b_ = (float)(t1), lo_ = (float)(z0), hi_ = (float)(z1);         \
        if (hi_ > H) hi_ = H;                                                                  \
        if (b_ - a_ > 1e-3f && hi_ - lo_ > 1e-3f) {                                            \
            float m_ = (a_ + b_) / 2;                                                          \
            box(&r->solid, (float)w->a[0] + ex * m_, (float)w->a[1] + ey * m_, lo_, hi_,       \
                (b_ - a_) / 2, ht, yaw, side, hi_ >= H - 1e-3f ? top : side);                  \
        }                                                                                      \
    } while (0)

    /* openings sorted by position */
    int idx[64], n = w->n_ops < 64 ? w->n_ops : 64;
    for (int k = 0; k < n; k++) idx[k] = k;
    for (int a = 0; a < n; a++)
        for (int b = a + 1; b < n; b++)
            if (w->ops[idx[b]].from < w->ops[idx[a]].from) { int t = idx[a]; idx[a] = idx[b]; idx[b] = t; }

    double cur = 0;
    for (int k = 0; k < n; k++) {
        const sc_opening_t *op = &w->ops[idx[k]];
        double f = op->from < cur ? cur : op->from, t = op->to > L ? L : op->to;
        if (t <= f) continue;
        PIECE(cur, f, 0, w->height);
        if (op->bottom > 0.01) PIECE(f, t, 0, op->bottom);
        if (op->top < w->height - 0.01) PIECE(f, t, op->top, w->height);
        if (strcmp(op->type, "window") == 0 && op->bottom < H) {
            float m = (float)(f + t) / 2, z1 = (float)(op->top < H ? op->top : H);
            box(&r->glass, (float)w->a[0] + ex * m, (float)w->a[1] + ey * m, (float)op->bottom, z1,
                (float)(t - f) / 2, 0.015f, yaw, glass, glass);
        }
        cur = t;
    }
    PIECE(cur, L, 0, w->height);
#undef PIECE
}

void rend_init(renderer_t *r)
{
    memset(r, 0, sizeof(*r));
    r->prog = gl_program(VS, FS);
    r->u_mvp = p_glGetUniformLocation(r->prog, "uMVP");
    r->u_light = p_glGetUniformLocation(r->prog, "uLight");
    r->u_lit = p_glGetUniformLocation(r->prog, "uLit");
    r->u_tint = p_glGetUniformLocation(r->prog, "uTint");
    gl_batch_init(&r->solid, GL_TRIANGLES);
    gl_batch_init(&r->glass, GL_TRIANGLES);
    gl_batch_init(&r->lines, GL_LINES);
    gl_batch_init(&r->overlay, GL_LINES);
    gl_batch_init(&r->mesh, GL_TRIANGLES);
}

void rend_build(renderer_t *r, const scene_t *s, const view_opts_t *o, sel_t sel, int hover_handle)
{
    gl_batch_clear(&r->solid);
    gl_batch_clear(&r->glass);
    gl_batch_clear(&r->lines);
    gl_batch_clear(&r->overlay);

    /* floor + grid */
    double bd[4];
    scene_bounds(s, bd);
    float x0 = (float)floor(bd[0]) - 1, y0 = (float)floor(bd[1]) - 1;
    float x1 = (float)ceil(bd[2]) + 1, y1 = (float)ceil(bd[3]) + 1;
    float floor_c[4] = { 0.20f, 0.21f, 0.23f, 1 };
    quad(&r->solid, v3_(x0, y0, -0.002f), v3_(x1, y0, -0.002f), v3_(x1, y1, -0.002f), v3_(x0, y1, -0.002f),
         v3_(0, 0, 1), floor_c);
    float grid[4] = { 0.30f, 0.31f, 0.34f, 1 };
    for (float x = x0; x <= x1 + 1e-3f; x += 1) line(&r->lines, v3_(x, y0, 0.001f), v3_(x, y1, 0.001f), grid);
    for (float y = y0; y <= y1 + 1e-3f; y += 1) line(&r->lines, v3_(x0, y, 0.001f), v3_(x1, y, 0.001f), grid);

    for (int i = 0; i < s->n_walls; i++) {
        wall_geometry(r, &s->walls[i], o, sel.kind == SEL_WALL && sel.index == i);
    }

    if (o->show_objects) {
        for (int i = 0; i < s->n_objs; i++) {
            const sc_object_t *b = &s->objs[i];
            float c[4], t[4];
            type_color(b->type, c);
            bool selected = sel.kind == SEL_OBJECT && sel.index == i;
            if (selected) {
                for (int k = 0; k < 3; k++) c[k] = c[k] * 0.6f + 0.4f;
            }
            for (int k = 0; k < 4; k++) t[k] = k < 3 ? c[k] * 1.08f : 1;
            float z0 = (float)(b->center[2] - b->size[2] / 2), z1 = (float)(b->center[2] + b->size[2] / 2);
            if (b->shape == SC_CYLINDER) {
                cylinder(&r->solid, (float)b->center[0], (float)b->center[1], z0, z1, (float)b->size[0] / 2, c, t);
            } else {
                box(&r->solid, (float)b->center[0], (float)b->center[1], z0, z1, (float)b->size[0] / 2,
                    (float)b->size[1] / 2, (float)b->yaw, c, t);
            }
        }
    }

    if (o->show_markers) {
        for (int i = 0; i < s->n_marks; i++) {
            const sc_marker_t *m = &s->marks[i];
            bool node = strcmp(m->kind, "node") == 0;
            bool selected = sel.kind == SEL_MARKER && sel.index == i;
            float c[4] = { node ? 0.35f : 0.85f, node ? 0.90f : 0.45f, node ? 0.50f : 0.90f, 1 };
            if (selected) { c[0] = 1; c[1] = 0.9f; c[2] = 0.3f; }
            v3 p = v3_((float)m->pos[0], (float)m->pos[1], (float)m->pos[2]);
            diamond(&r->solid, p, 0.09f, c);
            line(&r->overlay, v3_(p.x, p.y, 0), p, c);
        }
    }

    /* selection outline + wall handles (drawn on top) */
    float hl[4] = { 1.0f, 0.85f, 0.25f, 1 };
    if (sel.kind == SEL_OBJECT && sel.index < s->n_objs) {
        const sc_object_t *b = &s->objs[sel.index];
        float z0 = (float)(b->center[2] - b->size[2] / 2), z1 = (float)(b->center[2] + b->size[2] / 2);
        box_edges(&r->overlay, (float)b->center[0], (float)b->center[1], z0, z1, (float)b->size[0] / 2,
                  (float)b->size[1] / 2, b->shape == SC_CYLINDER ? 0 : (float)b->yaw, hl);
    } else if (sel.kind == SEL_WALL && sel.index < s->n_walls) {
        const sc_wall_t *w = &s->walls[sel.index];
        double dx = w->b[0] - w->a[0], dy = w->b[1] - w->a[1], L = sqrt(dx * dx + dy * dy);
        float H = wall_draw_height(w, o);
        box_edges(&r->overlay, (float)(w->a[0] + w->b[0]) / 2, (float)(w->a[1] + w->b[1]) / 2, 0, H,
                  (float)L / 2, (float)w->thickness / 2, (float)(atan2(dy, dx) * 180 / 3.14159265), hl);
        for (int e = 0; e < 2; e++) {
            const double *p = e ? w->b : w->a;
            float hc[4] = { 1, hover_handle == e ? 1.0f : 0.55f, 0.2f, 1 };
            diamond(&r->solid, v3_((float)p[0], (float)p[1], H + 0.12f), hover_handle == e ? 0.12f : 0.09f, hc);
        }
    }
}

void rend_set_mesh(renderer_t *r, const objmesh_t *m)
{
    gl_batch_clear(&r->mesh);
    if (!m || !m->tri) return;
    for (int i = 0; i < m->n_tri; i++) {
        const float *t = m->tri + 9 * i;
        v3 a = v3_(t[0], t[1], t[2]), b = v3_(t[3], t[4], t[5]), c = v3_(t[6], t[7], t[8]);
        v3 n = v3_norm(v3_cross(v3_sub(b, a), v3_sub(c, a)));
        float N[3] = { n.x, n.y, n.z };
        float col[4] = { 0.82f, 0.84f, 0.88f, 1 };
        gl_batch_vertex(&r->mesh, t, N, col);
        gl_batch_vertex(&r->mesh, t + 3, N, col);
        gl_batch_vertex(&r->mesh, t + 6, N, col);
    }
    gl_batch_upload(&r->mesh);
}

void rend_draw(renderer_t *r, const camera_t *c, const view_opts_t *o)
{
    glViewport(c->vx, c->vy, c->vw, c->vh);
    glEnable(GL_SCISSOR_TEST);
    glScissor(c->vx, c->vy, c->vw, c->vh);
    glClearColor(0.11f, 0.12f, 0.14f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_CULL_FACE);
    glEnable(GL_MULTISAMPLE);

    p_glUseProgram(r->prog);
    p_glUniformMatrix4fv(r->u_mvp, 1, GL_FALSE, c->vp.m);
    v3 L = v3_norm(v3_(0.35f, 0.25f, 0.9f));
    float lv[3] = { L.x, L.y, L.z }, white[4] = { 1, 1, 1, 1 };
    p_glUniform3fv(r->u_light, 1, lv);
    p_glUniform4fv(r->u_tint, 1, white);

    p_glUniform1f(r->u_lit, 1);
    gl_batch_draw(&r->solid);
    p_glUniform1f(r->u_lit, 0);
    gl_batch_draw(&r->lines);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    if (o->show_mesh && r->mesh.n) {
        float tint[4] = { 1, 1, 1, o->mesh_alpha };
        p_glUniform4fv(r->u_tint, 1, tint);
        p_glUniform1f(r->u_lit, 1);
        gl_batch_draw(&r->mesh);
        p_glUniform4fv(r->u_tint, 1, white);
    }
    p_glUniform1f(r->u_lit, 1);
    gl_batch_draw(&r->glass);
    glDepthMask(GL_TRUE);

    glDisable(GL_DEPTH_TEST);
    p_glUniform1f(r->u_lit, 0);
    glLineWidth(2);
    gl_batch_draw(&r->overlay);
    glLineWidth(1);

    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    p_glUseProgram(0);
}

/* ------------------------------------------------------------------ */
/* Picking                                                             */

/* Ray vs oriented box; returns t (or FLT_MAX) and the hit normal. */
static float ray_obb(v3 o, v3 d, float cx, float cy, float z0, float z1, float hx, float hy, float yaw, v3 *nrm)
{
    float cs = cosf(DEG(yaw)), sn = sinf(DEG(yaw));
    v3 ex = v3_(cs, sn, 0), ey = v3_(-sn, cs, 0), ez = v3_(0, 0, 1);
    v3 c = v3_(cx, cy, (z0 + z1) / 2);
    float h[3] = { hx, hy, (z1 - z0) / 2 };
    v3 ax[3] = { ex, ey, ez };
    v3 rel = v3_sub(c, o);
    float tmin = -FLT_MAX, tmax = FLT_MAX;
    int face = 0;
    float fsign = 1;
    for (int i = 0; i < 3; i++) {
        float e = v3_dot(ax[i], rel), f = v3_dot(ax[i], d);
        if (fabsf(f) > 1e-7f) {
            float t1 = (e + h[i]) / f, t2 = (e - h[i]) / f;
            float s = -1;
            if (t1 > t2) { float t = t1; t1 = t2; t2 = t; s = 1; }
            if (t1 > tmin) { tmin = t1; face = i; fsign = s * (f > 0 ? 1.0f : -1.0f) * -1.0f; }
            if (t2 < tmax) tmax = t2;
            if (tmin > tmax || tmax < 0) return FLT_MAX;
        } else if (-e - h[i] > 0 || -e + h[i] < 0) {
            return FLT_MAX;
        }
    }
    float t = tmin > 0 ? tmin : tmax;
    if (nrm) {
        v3 n = ax[face];
        if (v3_dot(n, d) > 0) n = v3_scale(n, -1);
        (void)fsign;
        *nrm = n;
    }
    return t;
}

static float ray_sphere(v3 o, v3 d, v3 c, float r)
{
    v3 oc = v3_sub(o, c);
    float b = v3_dot(oc, d), cc = v3_dot(oc, oc) - r * r, disc = b * b - cc;
    if (disc < 0) return FLT_MAX;
    float t = -b - sqrtf(disc);
    return t > 0 ? t : FLT_MAX;
}

static float ray_tri(v3 o, v3 d, const float *t, v3 *n)
{
    v3 a = v3_(t[0], t[1], t[2]), b = v3_(t[3], t[4], t[5]), c = v3_(t[6], t[7], t[8]);
    v3 e1 = v3_sub(b, a), e2 = v3_sub(c, a), p = v3_cross(d, e2);
    float det = v3_dot(e1, p);
    if (fabsf(det) < 1e-9f) return FLT_MAX;
    float inv = 1 / det;
    v3 s = v3_sub(o, a);
    float u = v3_dot(s, p) * inv;
    if (u < 0 || u > 1) return FLT_MAX;
    v3 q = v3_cross(s, e1);
    float v = v3_dot(d, q) * inv;
    if (v < 0 || u + v > 1) return FLT_MAX;
    float tt = v3_dot(e2, q) * inv;
    if (tt <= 1e-4f) return FLT_MAX;
    *n = v3_norm(v3_cross(e1, e2));
    if (v3_dot(*n, d) > 0) *n = v3_scale(*n, -1);
    return tt;
}

bool pick(const scene_t *s, const view_opts_t *o, const objmesh_t *mesh, v3 ro, v3 rd, sel_t selected,
          bool surfaces, hit_t *out)
{
    hit_t best;
    memset(&best, 0, sizeof(best));
    best.t = FLT_MAX;
    best.handle = -1;

    if (!surfaces && selected.kind == SEL_WALL && selected.index < s->n_walls) {
        const sc_wall_t *w = &s->walls[selected.index];
        float H = wall_draw_height(w, o);
        for (int e = 0; e < 2; e++) {
            const double *p = e ? w->b : w->a;
            float t = ray_sphere(ro, rd, v3_((float)p[0], (float)p[1], H + 0.12f), 0.16f);
            if (t < best.t) {
                best.t = t;
                best.sel = selected;
                best.handle = e;
            }
        }
        if (best.handle >= 0) {
            best.p = v3_add(ro, v3_scale(rd, best.t));
            *out = best;
            return true;
        }
    }

    if (o->show_markers && !surfaces) {
        for (int i = 0; i < s->n_marks; i++) {
            const sc_marker_t *m = &s->marks[i];
            float t = ray_sphere(ro, rd, v3_((float)m->pos[0], (float)m->pos[1], (float)m->pos[2]), 0.13f);
            if (t < best.t) {
                best.t = t;
                best.sel.kind = SEL_MARKER;
                best.sel.index = i;
                best.n = v3_(0, 0, 1);
            }
        }
    }
    for (int i = 0; i < s->n_walls; i++) {
        const sc_wall_t *w = &s->walls[i];
        double dx = w->b[0] - w->a[0], dy = w->b[1] - w->a[1], L = sqrt(dx * dx + dy * dy);
        v3 n;
        float t = ray_obb(ro, rd, (float)(w->a[0] + w->b[0]) / 2, (float)(w->a[1] + w->b[1]) / 2, 0,
                          wall_draw_height(w, o), (float)L / 2, (float)w->thickness / 2,
                          (float)(atan2(dy, dx) * 180 / 3.14159265), &n);
        if (t < best.t) {
            best.t = t;
            best.sel.kind = SEL_WALL;
            best.sel.index = i;
            best.n = n;
        }
    }
    if (o->show_objects) {
        for (int i = 0; i < s->n_objs; i++) {
            const sc_object_t *b = &s->objs[i];
            v3 n;
            float t = ray_obb(ro, rd, (float)b->center[0], (float)b->center[1],
                              (float)(b->center[2] - b->size[2] / 2), (float)(b->center[2] + b->size[2] / 2),
                              (float)b->size[0] / 2, (float)b->size[1] / 2,
                              b->shape == SC_CYLINDER ? 0 : (float)b->yaw, &n);
            if (t < best.t) {
                best.t = t;
                best.sel.kind = SEL_OBJECT;
                best.sel.index = i;
                best.n = n;
            }
        }
    }
    if (surfaces && o->show_mesh && mesh && mesh->tri) {
        for (int i = 0; i < mesh->n_tri; i++) {
            v3 n;
            float t = ray_tri(ro, rd, mesh->tri + 9 * i, &n);
            if (t < best.t) {
                best.t = t;
                best.sel.kind = SEL_NONE;
                best.mesh = true;
                best.n = n;
            }
        }
    }
    /* floor plane */
    if (fabsf(rd.z) > 1e-6f) {
        float t = -ro.z / rd.z;
        if (t > 0 && t < best.t && (surfaces || best.t == FLT_MAX)) {
            if (surfaces || best.sel.kind == SEL_NONE) {
                best.t = t;
                best.sel.kind = SEL_NONE;
                best.floor = true;
                best.mesh = false;
                best.n = v3_(0, 0, 1);
            }
        }
    }
    if (best.t == FLT_MAX) return false;
    best.p = v3_add(ro, v3_scale(rd, best.t));
    *out = best;
    return true;
}
