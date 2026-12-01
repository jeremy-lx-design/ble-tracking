#include "jcl_scene.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

const char *const SC_OBJECT_TYPES[] = {
    "bed", "sofa", "table", "desk", "chair", "cabinet", "shelf", "counter",
    "appliance", "tv", "plant", "round", "object",
};
const int SC_N_OBJECT_TYPES = sizeof(SC_OBJECT_TYPES) / sizeof(SC_OBJECT_TYPES[0]);
const char *const SC_MATERIALS[] = { "drywall", "concrete", "brick", "wood", "glass", "metal" };
const int SC_N_MATERIALS = sizeof(SC_MATERIALS) / sizeof(SC_MATERIALS[0]);

void scene_init(scene_t *s)
{
    memset(s, 0, sizeof(*s));
    s->ceiling = 2.5;
    s->next_id = 1;
}

void scene_free(scene_t *s)
{
    for (int i = 0; i < s->n_walls; i++) free(s->walls[i].ops);
    free(s->walls);
    free(s->objs);
    free(s->marks);
    char path[512];
    memcpy(path, s->path, sizeof(path));
    scene_init(s);
    memcpy(s->path, path, sizeof(path));
}

#define GROW(arr, n, cap)                                          \
    do {                                                           \
        if ((n) == (cap)) {                                        \
            (cap) = (cap) ? (cap) * 2 : 16;                        \
            (arr) = realloc((arr), sizeof(*(arr)) * (size_t)(cap)); \
        }                                                          \
    } while (0)

sc_wall_t *scene_add_wall(scene_t *s)
{
    GROW(s->walls, s->n_walls, s->cap_walls);
    sc_wall_t *w = &s->walls[s->n_walls++];
    memset(w, 0, sizeof(*w));
    snprintf(w->id, sizeof(w->id), "w%d", s->next_id++);
    w->thickness = 0.12;
    w->height = s->ceiling;
    snprintf(w->material, sizeof(w->material), "drywall");
    w->sides = 2;
    return w;
}

sc_object_t *scene_add_object(scene_t *s)
{
    GROW(s->objs, s->n_objs, s->cap_objs);
    sc_object_t *o = &s->objs[s->n_objs++];
    memset(o, 0, sizeof(*o));
    snprintf(o->id, sizeof(o->id), "o%d", s->next_id++);
    snprintf(o->type, sizeof(o->type), "object");
    o->size[0] = o->size[1] = 0.6;
    o->size[2] = 0.8;
    o->center[2] = 0.4;
    return o;
}

sc_marker_t *scene_add_marker(scene_t *s)
{
    GROW(s->marks, s->n_marks, s->cap_marks);
    sc_marker_t *m = &s->marks[s->n_marks++];
    memset(m, 0, sizeof(*m));
    snprintf(m->id, sizeof(m->id), "cal-%d", s->next_id++);
    snprintf(m->kind, sizeof(m->kind), "calibration");
    return m;
}

void scene_delete_wall(scene_t *s, int i)
{
    free(s->walls[i].ops);
    memmove(&s->walls[i], &s->walls[i + 1], sizeof(*s->walls) * (size_t)(s->n_walls - i - 1));
    s->n_walls--;
}

void scene_delete_object(scene_t *s, int i)
{
    memmove(&s->objs[i], &s->objs[i + 1], sizeof(*s->objs) * (size_t)(s->n_objs - i - 1));
    s->n_objs--;
}

void scene_delete_marker(scene_t *s, int i)
{
    memmove(&s->marks[i], &s->marks[i + 1], sizeof(*s->marks) * (size_t)(s->n_marks - i - 1));
    s->n_marks--;
}

void scene_wall_add_opening(sc_wall_t *w, const char *type, double from, double to)
{
    w->ops = realloc(w->ops, sizeof(*w->ops) * (size_t)(w->n_ops + 1));
    sc_opening_t *o = &w->ops[w->n_ops++];
    memset(o, 0, sizeof(*o));
    snprintf(o->type, sizeof(o->type), "%s", type);
    o->from = from;
    o->to = to;
    bool win = strcmp(type, "window") == 0;
    o->bottom = win ? 0.9 : 0.0;
    o->top = win ? 2.1 : 2.05;
}

void scene_wall_delete_opening(sc_wall_t *w, int i)
{
    memmove(&w->ops[i], &w->ops[i + 1], sizeof(*w->ops) * (size_t)(w->n_ops - i - 1));
    w->n_ops--;
}

void scene_bounds(const scene_t *s, double b[4])
{
    b[0] = b[1] = 1e9;
    b[2] = b[3] = -1e9;
#define EXT(x, y) do { if ((x) < b[0]) b[0] = (x); if ((y) < b[1]) b[1] = (y); \
                       if ((x) > b[2]) b[2] = (x); if ((y) > b[3]) b[3] = (y); } while (0)
    for (int i = 0; i < s->n_walls; i++) {
        EXT(s->walls[i].a[0], s->walls[i].a[1]);
        EXT(s->walls[i].b[0], s->walls[i].b[1]);
    }
    for (int i = 0; i < s->n_objs; i++) EXT(s->objs[i].center[0], s->objs[i].center[1]);
    for (int i = 0; i < s->n_marks; i++) EXT(s->marks[i].pos[0], s->marks[i].pos[1]);
#undef EXT
    if (b[0] > b[2]) {
        b[0] = b[1] = -2;
        b[2] = b[3] = 2;
    }
}

/* ---- JSON ---- */

static void get_str(const cJSON *o, const char *k, char *dst, size_t cap, const char *def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    snprintf(dst, cap, "%s", cJSON_IsString(v) ? v->valuestring : def);
}

static double get_num(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static void get_vec(const cJSON *o, const char *k, double *dst, int n)
{
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(o, k);
    for (int i = 0; i < n; i++) {
        const cJSON *v = cJSON_GetArrayItem(a, i);
        dst[i] = cJSON_IsNumber(v) ? v->valuedouble : 0;
    }
}

static int id_number(const char *id)
{
    const char *p = id;
    while (*p && (*p < '0' || *p > '9')) p++;
    return *p ? atoi(p) : 0;
}

static bool from_json(scene_t *s, const cJSON *o)
{
    scene_free(s);
    if (!cJSON_IsObject(o)) return false;
    s->ceiling = get_num(o, "ceiling", 2.5);
    const cJSON *src = cJSON_GetObjectItemCaseSensitive(o, "source");
    get_str(src, "mesh", s->mesh, sizeof(s->mesh), "");
    const cJSON *T = cJSON_GetObjectItemCaseSensitive(src, "transform");
    if (cJSON_GetArraySize(T) == 4) {
        int k = 0;
        const cJSON *row;
        cJSON_ArrayForEach(row, T)
        {
            const cJSON *v;
            cJSON_ArrayForEach(v, row)
            {
                if (k < 16) s->T[k++] = cJSON_IsNumber(v) ? v->valuedouble : 0;
            }
        }
        s->has_T = k == 16;
    }

    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(o, "walls"))
    {
        sc_wall_t *w = scene_add_wall(s);
        get_str(e, "id", w->id, sizeof(w->id), w->id);
        get_vec(e, "a", w->a, 2);
        get_vec(e, "b", w->b, 2);
        w->thickness = get_num(e, "thickness", 0.12);
        w->height = get_num(e, "height", s->ceiling);
        get_str(e, "material", w->material, sizeof(w->material), "drywall");
        w->sides = (int)get_num(e, "sides", 2);
        const cJSON *op;
        cJSON_ArrayForEach(op, cJSON_GetObjectItemCaseSensitive(e, "openings"))
        {
            char type[12];
            get_str(op, "type", type, sizeof(type), "door");
            scene_wall_add_opening(w, type, get_num(op, "from", 0), get_num(op, "to", 0.8));
            sc_opening_t *x = &w->ops[w->n_ops - 1];
            x->bottom = get_num(op, "bottom", x->bottom);
            x->top = get_num(op, "top", x->top);
        }
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(o, "objects"))
    {
        sc_object_t *b = scene_add_object(s);
        get_str(e, "id", b->id, sizeof(b->id), b->id);
        get_str(e, "type", b->type, sizeof(b->type), "object");
        get_str(e, "name", b->name, sizeof(b->name), "");
        char shape[16];
        get_str(e, "shape", shape, sizeof(shape), "box");
        b->shape = strcmp(shape, "cylinder") == 0 ? SC_CYLINDER : SC_BOX;
        get_vec(e, "center", b->center, 3);
        get_vec(e, "size", b->size, 3);
        b->yaw = get_num(e, "yaw", 0);
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(o, "markers"))
    {
        sc_marker_t *m = scene_add_marker(s);
        get_str(e, "id", m->id, sizeof(m->id), m->id);
        get_str(e, "kind", m->kind, sizeof(m->kind), "calibration");
        get_vec(e, "pos", m->pos, 3);
    }
    /* keep generated ids unique */
    int mx = 0;
    for (int i = 0; i < s->n_walls; i++) if (id_number(s->walls[i].id) > mx) mx = id_number(s->walls[i].id);
    for (int i = 0; i < s->n_objs; i++) if (id_number(s->objs[i].id) > mx) mx = id_number(s->objs[i].id);
    for (int i = 0; i < s->n_marks; i++) if (id_number(s->marks[i].id) > mx) mx = id_number(s->marks[i].id);
    s->next_id = mx + 1;
    return true;
}

static cJSON *vec(const double *v, int n)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(a, cJSON_CreateNumber(round(v[i] * 1000) / 1000));
    return a;
}

static cJSON *to_json(const scene_t *s)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "version", 1);
    cJSON_AddStringToObject(o, "units", "m");
    cJSON *src = cJSON_AddObjectToObject(o, "source");
    cJSON_AddStringToObject(src, "mesh", s->mesh);
    if (s->has_T) {
        cJSON *T = cJSON_AddArrayToObject(src, "transform");
        for (int r = 0; r < 4; r++) cJSON_AddItemToArray(T, vec(&s->T[r * 4], 4));
    }
    cJSON_AddNumberToObject(o, "ceiling", round(s->ceiling * 1000) / 1000);
    cJSON *walls = cJSON_AddArrayToObject(o, "walls");
    for (int i = 0; i < s->n_walls; i++) {
        const sc_wall_t *w = &s->walls[i];
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "id", w->id);
        cJSON_AddItemToObject(e, "a", vec(w->a, 2));
        cJSON_AddItemToObject(e, "b", vec(w->b, 2));
        cJSON_AddNumberToObject(e, "thickness", round(w->thickness * 1000) / 1000);
        cJSON_AddNumberToObject(e, "height", round(w->height * 1000) / 1000);
        cJSON_AddStringToObject(e, "material", w->material);
        cJSON_AddNumberToObject(e, "sides", w->sides);
        cJSON *ops = cJSON_AddArrayToObject(e, "openings");
        for (int k = 0; k < w->n_ops; k++) {
            const sc_opening_t *op = &w->ops[k];
            cJSON *x = cJSON_CreateObject();
            cJSON_AddStringToObject(x, "type", op->type);
            cJSON_AddNumberToObject(x, "from", round(op->from * 1000) / 1000);
            cJSON_AddNumberToObject(x, "to", round(op->to * 1000) / 1000);
            cJSON_AddNumberToObject(x, "bottom", round(op->bottom * 1000) / 1000);
            cJSON_AddNumberToObject(x, "top", round(op->top * 1000) / 1000);
            cJSON_AddItemToArray(ops, x);
        }
        cJSON_AddItemToArray(walls, e);
    }
    cJSON *objs = cJSON_AddArrayToObject(o, "objects");
    for (int i = 0; i < s->n_objs; i++) {
        const sc_object_t *b = &s->objs[i];
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "id", b->id);
        cJSON_AddStringToObject(e, "type", b->type);
        if (b->name[0]) cJSON_AddStringToObject(e, "name", b->name);
        cJSON_AddStringToObject(e, "shape", b->shape == SC_CYLINDER ? "cylinder" : "box");
        cJSON_AddItemToObject(e, "center", vec(b->center, 3));
        cJSON_AddItemToObject(e, "size", vec(b->size, 3));
        cJSON_AddNumberToObject(e, "yaw", round(b->yaw * 100) / 100);
        cJSON_AddItemToArray(objs, e);
    }
    cJSON *marks = cJSON_AddArrayToObject(o, "markers");
    for (int i = 0; i < s->n_marks; i++) {
        const sc_marker_t *m = &s->marks[i];
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "id", m->id);
        cJSON_AddStringToObject(e, "kind", m->kind);
        cJSON_AddItemToObject(e, "pos", vec(m->pos, 3));
        cJSON_AddItemToArray(marks, e);
    }
    return o;
}

char *scene_to_string(const scene_t *s)
{
    cJSON *o = to_json(s);
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return txt;
}

bool scene_from_string(scene_t *s, const char *json)
{
    cJSON *o = cJSON_Parse(json);
    bool ok = from_json(s, o);
    cJSON_Delete(o);
    return ok;
}

static char *read_file(const char *path, char *err, int cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, cap, "can't open %s", path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    size_t rd = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[rd] = '\0';
    return buf;
}

static bool write_json(cJSON *o, const char *path, char *err, int cap)
{
    char *txt = cJSON_Print(o);
    FILE *f = fopen(path, "wb");
    if (!f) {
        snprintf(err, cap, "can't write %s", path);
        cJSON_free(txt);
        return false;
    }
    fputs(txt, f);
    fclose(f);
    cJSON_free(txt);
    return true;
}

bool scene_load(scene_t *s, const char *path, char *err, int cap)
{
    char *txt = read_file(path, err, cap);
    if (!txt) return false;
    cJSON *o = cJSON_Parse(txt);
    free(txt);
    if (!o) {
        snprintf(err, cap, "invalid JSON in %s", path);
        return false;
    }
    bool ok = from_json(s, o);
    cJSON_Delete(o);
    if (ok) snprintf(s->path, sizeof(s->path), "%s", path);
    return ok;
}

bool scene_save(const scene_t *s, const char *path, char *err, int cap)
{
    cJSON *o = to_json(s);
    bool ok = write_json(o, path, err, cap);
    cJSON_Delete(o);
    return ok;
}

bool scene_export_floorplan(const scene_t *s, const char *path, char *err, int cap)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "units", "m");
    cJSON *walls = cJSON_AddArrayToObject(o, "walls");
    for (int i = 0; i < s->n_walls; i++) {
        const sc_wall_t *w = &s->walls[i];
        double dx = w->b[0] - w->a[0], dy = w->b[1] - w->a[1];
        double L = sqrt(dx * dx + dy * dy);
        if (L < 1e-6) continue;
        double ex = dx / L, ey = dy / L;
        /* openings sorted by position */
        int idx[64], n = w->n_ops < 64 ? w->n_ops : 64;
        for (int k = 0; k < n; k++) idx[k] = k;
        for (int a = 0; a < n; a++)
            for (int b = a + 1; b < n; b++)
                if (w->ops[idx[b]].from < w->ops[idx[a]].from) { int t = idx[a]; idx[a] = idx[b]; idx[b] = t; }
        double cur = 0;
        for (int k = 0; k <= n; k++) {
            double from = k < n ? w->ops[idx[k]].from : L;
            if (from > cur + 0.02) {
                double p0[2] = { w->a[0] + ex * cur, w->a[1] + ey * cur };
                double p1[2] = { w->a[0] + ex * from, w->a[1] + ey * from };
                cJSON *e = cJSON_CreateObject();
                cJSON_AddItemToObject(e, "a", vec(p0, 2));
                cJSON_AddItemToObject(e, "b", vec(p1, 2));
                cJSON_AddStringToObject(e, "material", w->material);
                cJSON_AddItemToArray(walls, e);
            }
            if (k < n) {
                const sc_opening_t *op = &w->ops[idx[k]];
                if (strcmp(op->type, "window") == 0) {
                    double p0[2] = { w->a[0] + ex * op->from, w->a[1] + ey * op->from };
                    double p1[2] = { w->a[0] + ex * op->to, w->a[1] + ey * op->to };
                    cJSON *e = cJSON_CreateObject();
                    cJSON_AddItemToObject(e, "a", vec(p0, 2));
                    cJSON_AddItemToObject(e, "b", vec(p1, 2));
                    cJSON_AddStringToObject(e, "material", "glass");
                    cJSON_AddItemToArray(walls, e);
                }
                if (op->to > cur) cur = op->to;
            }
        }
    }
    cJSON_AddArrayToObject(o, "rooms");
    cJSON *cal = cJSON_AddArrayToObject(o, "calibration_points");
    cJSON *nodes = cJSON_AddArrayToObject(o, "nodes");
    for (int i = 0; i < s->n_marks; i++) {
        const sc_marker_t *m = &s->marks[i];
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "id", m->id);
        cJSON_AddItemToObject(e, "pos", vec(m->pos, 3));
        cJSON_AddItemToArray(strcmp(m->kind, "node") == 0 ? nodes : cal, e);
    }
    bool ok = write_json(o, path, err, cap);
    cJSON_Delete(o);
    return ok;
}
