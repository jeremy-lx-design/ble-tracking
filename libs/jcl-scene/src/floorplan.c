#include "jcl_floorplan.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

void jcl_fp_free(jcl_floorplan_t *fp)
{
    for (int i = 0; i < fp->n_rooms; i++) {
        free(fp->rooms[i].pts);
    }
    free(fp->walls);
    free(fp->rooms);
    free(fp->points);
    free(fp->nodes);
    free(fp->objects);
    memset(fp, 0, sizeof(*fp));
}

static bool get_xy(const cJSON *a, double out[2])
{
    if (!cJSON_IsArray(a) || cJSON_GetArraySize(a) < 2) return false;
    for (int i = 0; i < 2; i++) {
        const cJSON *v = cJSON_GetArrayItem(a, i);
        if (!cJSON_IsNumber(v)) return false;
        out[i] = v->valuedouble;
    }
    return true;
}

static void grow(jcl_floorplan_t *fp, const double p[2])
{
    if (p[0] < fp->min[0]) fp->min[0] = p[0];
    if (p[1] < fp->min[1]) fp->min[1] = p[1];
    if (p[0] > fp->max[0]) fp->max[0] = p[0];
    if (p[1] > fp->max[1]) fp->max[1] = p[1];
}

bool jcl_fp_load(jcl_floorplan_t *fp, const char *path, char *err, int errcap)
{
    jcl_fp_free(fp);
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, errcap, "can't open %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024) {
        fclose(f);
        snprintf(err, errcap, "bad file size");
        return false;
    }
    char *txt = malloc((size_t)sz + 1);
    size_t rd = fread(txt, 1, (size_t)sz, f);
    fclose(f);
    txt[rd] = '\0';
    cJSON *o = cJSON_Parse(txt);
    free(txt);
    if (!o) {
        snprintf(err, errcap, "invalid JSON");
        return false;
    }
    const cJSON *units = cJSON_GetObjectItemCaseSensitive(o, "units");
    if (cJSON_IsString(units) && strcmp(units->valuestring, "m") != 0) {
        cJSON_Delete(o);
        snprintf(err, errcap, "units must be \"m\"");
        return false;
    }

    fp->min[0] = fp->min[1] = 1e9;
    fp->max[0] = fp->max[1] = -1e9;

    const cJSON *e;
    const cJSON *walls = cJSON_GetObjectItemCaseSensitive(o, "walls");
    /* Scene files (bletrack-scene) have openings per wall: each one can add
     * two segments (rest of the wall + window glass). */
    int cap = 1;
    cJSON_ArrayForEach(e, walls)
    {
        cap += 1 + 2 * cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(e, "openings"));
    }
    fp->walls = calloc((size_t)cap, sizeof(jcl_fp_wall_t));
    cJSON_ArrayForEach(e, walls)
    {
        double a[2], b[2];
        if (!get_xy(cJSON_GetObjectItemCaseSensitive(e, "a"), a) ||
            !get_xy(cJSON_GetObjectItemCaseSensitive(e, "b"), b)) continue;
        const cJSON *mat = cJSON_GetObjectItemCaseSensitive(e, "material");
        const char *material = cJSON_IsString(mat) ? mat->valuestring : "";
        grow(fp, a);
        grow(fp, b);

        double dx = b[0] - a[0], dy = b[1] - a[1], L = sqrt(dx * dx + dy * dy);
        if (L < 1e-6) continue;
        double ex = dx / L, ey = dy / L;

        /* openings sorted by position: doors become gaps, windows glass */
        const cJSON *ops = cJSON_GetObjectItemCaseSensitive(e, "openings");
        int n = cJSON_GetArraySize(ops);
        double from[64], to[64];
        bool glass[64];
        int k = 0;
        const cJSON *op;
        cJSON_ArrayForEach(op, ops)
        {
            if (k >= 64) break;
            const cJSON *f = cJSON_GetObjectItemCaseSensitive(op, "from");
            const cJSON *t = cJSON_GetObjectItemCaseSensitive(op, "to");
            const cJSON *ty = cJSON_GetObjectItemCaseSensitive(op, "type");
            if (!cJSON_IsNumber(f) || !cJSON_IsNumber(t)) continue;
            from[k] = f->valuedouble;
            to[k] = t->valuedouble;
            glass[k] = cJSON_IsString(ty) && strcmp(ty->valuestring, "window") == 0;
            k++;
        }
        n = k;
        for (int i = 0; i < n; i++) {
            for (int j = i + 1; j < n; j++) {
                if (from[j] < from[i]) {
                    double tf = from[i], tt = to[i];
                    bool tg = glass[i];
                    from[i] = from[j]; to[i] = to[j]; glass[i] = glass[j];
                    from[j] = tf; to[j] = tt; glass[j] = tg;
                }
            }
        }
        double cur = 0;
        for (int i = 0; i <= n; i++) {
            double f = i < n ? from[i] : L;
            if (f > cur + 0.02) {
                jcl_fp_wall_t *w = &fp->walls[fp->n_walls++];
                w->a[0] = a[0] + ex * cur; w->a[1] = a[1] + ey * cur;
                w->b[0] = a[0] + ex * f;   w->b[1] = a[1] + ey * f;
                snprintf(w->material, sizeof(w->material), "%s", material);
            }
            if (i < n) {
                if (glass[i]) {
                    jcl_fp_wall_t *w = &fp->walls[fp->n_walls++];
                    w->a[0] = a[0] + ex * from[i]; w->a[1] = a[1] + ey * from[i];
                    w->b[0] = a[0] + ex * to[i];   w->b[1] = a[1] + ey * to[i];
                    snprintf(w->material, sizeof(w->material), "glass");
                }
                if (to[i] > cur) cur = to[i];
            }
        }
    }

    const cJSON *rooms = cJSON_GetObjectItemCaseSensitive(o, "rooms");
    fp->rooms = calloc((size_t)cJSON_GetArraySize(rooms) + 1, sizeof(jcl_fp_room_t));
    cJSON_ArrayForEach(e, rooms)
    {
        jcl_fp_room_t *r = &fp->rooms[fp->n_rooms];
        const cJSON *poly = cJSON_GetObjectItemCaseSensitive(e, "poly");
        int n = cJSON_GetArraySize(poly);
        if (n < 3) continue;
        r->pts = calloc((size_t)n * 2, sizeof(double));
        const cJSON *p;
        cJSON_ArrayForEach(p, poly)
        {
            if (get_xy(p, &r->pts[r->n * 2])) {
                grow(fp, &r->pts[r->n * 2]);
                r->n++;
            }
        }
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(e, "name");
        snprintf(r->name, sizeof(r->name), "%s", cJSON_IsString(name) ? name->valuestring : "");
        fp->n_rooms++;
    }

    const cJSON *pts = cJSON_GetObjectItemCaseSensitive(o, "calibration_points");
    const cJSON *marks = cJSON_GetObjectItemCaseSensitive(o, "markers"); /* scene file */
    fp->points = calloc((size_t)(cJSON_GetArraySize(pts) + cJSON_GetArraySize(marks)) + 1, sizeof(jcl_fp_point_t));
    cJSON_ArrayForEach(e, pts)
    {
        jcl_fp_point_t *pt = &fp->points[fp->n_points];
        const cJSON *pos = cJSON_GetObjectItemCaseSensitive(e, "pos");
        if (!get_xy(pos, pt->pos)) continue;
        const cJSON *z = cJSON_GetArrayItem(pos, 2);
        pt->pos[2] = cJSON_IsNumber(z) ? z->valuedouble : 0;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(e, "id");
        snprintf(pt->id, sizeof(pt->id), "%s", cJSON_IsString(id) ? id->valuestring : "");
        grow(fp, pt->pos);
        fp->n_points++;
    }
    const cJSON *objs = cJSON_GetObjectItemCaseSensitive(o, "objects");
    fp->objects = calloc((size_t)cJSON_GetArraySize(objs) + 1, sizeof(jcl_fp_object_t));
    cJSON_ArrayForEach(e, objs)
    {
        jcl_fp_object_t *ob = &fp->objects[fp->n_objects];
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(e, "center");
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(e, "size");
        if (cJSON_GetArraySize(c) < 3 || cJSON_GetArraySize(sz) < 3) continue;
        for (int k = 0; k < 3; k++) {
            ob->center[k] = cJSON_GetArrayItem(c, k)->valuedouble;
            ob->size[k] = cJSON_GetArrayItem(sz, k)->valuedouble;
        }
        const cJSON *ty = cJSON_GetObjectItemCaseSensitive(e, "type");
        const cJSON *sh = cJSON_GetObjectItemCaseSensitive(e, "shape");
        const cJSON *yaw = cJSON_GetObjectItemCaseSensitive(e, "yaw");
        snprintf(ob->type, sizeof(ob->type), "%s", cJSON_IsString(ty) ? ty->valuestring : "object");
        ob->cylinder = cJSON_IsString(sh) && strcmp(sh->valuestring, "cylinder") == 0;
        ob->yaw = cJSON_IsNumber(yaw) ? yaw->valuedouble : 0;
        fp->n_objects++;
    }

    const cJSON *nodes = cJSON_GetObjectItemCaseSensitive(o, "nodes");
    fp->nodes = calloc((size_t)(cJSON_GetArraySize(nodes) + cJSON_GetArraySize(marks)) + 1, sizeof(jcl_fp_point_t));
    cJSON_ArrayForEach(e, marks)
    {
        const cJSON *kind = cJSON_GetObjectItemCaseSensitive(e, "kind");
        bool node = cJSON_IsString(kind) && strcmp(kind->valuestring, "node") == 0;
        jcl_fp_point_t *pt = node ? &fp->nodes[fp->n_nodes] : &fp->points[fp->n_points];
        const cJSON *pos = cJSON_GetObjectItemCaseSensitive(e, "pos");
        if (!get_xy(pos, pt->pos)) continue;
        const cJSON *z = cJSON_GetArrayItem(pos, 2);
        pt->pos[2] = cJSON_IsNumber(z) ? z->valuedouble : 0;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(e, "id");
        snprintf(pt->id, sizeof(pt->id), "%s", cJSON_IsString(id) ? id->valuestring : "");
        grow(fp, pt->pos);
        if (node) fp->n_nodes++; else fp->n_points++;
    }
    cJSON_ArrayForEach(e, nodes)
    {
        jcl_fp_point_t *pt = &fp->nodes[fp->n_nodes];
        const cJSON *pos = cJSON_GetObjectItemCaseSensitive(e, "pos");
        if (!get_xy(pos, pt->pos)) continue;
        const cJSON *z = cJSON_GetArrayItem(pos, 2);
        pt->pos[2] = cJSON_IsNumber(z) ? z->valuedouble : 0;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(e, "id");
        snprintf(pt->id, sizeof(pt->id), "%s", cJSON_IsString(id) ? id->valuestring : "");
        fp->n_nodes++;
    }
    cJSON_Delete(o);

    if (fp->min[0] > fp->max[0]) {
        fp->min[0] = fp->min[1] = 0;
        fp->max[0] = fp->max[1] = 1;
    }
    fp->loaded = true;
    return true;
}
