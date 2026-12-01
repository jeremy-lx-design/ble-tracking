#include "floorplan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

void fp_free(floorplan_t *fp)
{
    for (int i = 0; i < fp->n_rooms; i++) {
        free(fp->rooms[i].pts);
    }
    free(fp->walls);
    free(fp->rooms);
    free(fp->points);
    free(fp->nodes);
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

static void grow(floorplan_t *fp, const double p[2])
{
    if (p[0] < fp->min[0]) fp->min[0] = p[0];
    if (p[1] < fp->min[1]) fp->min[1] = p[1];
    if (p[0] > fp->max[0]) fp->max[0] = p[0];
    if (p[1] > fp->max[1]) fp->max[1] = p[1];
}

bool fp_load(floorplan_t *fp, const char *path, char *err, int errcap)
{
    fp_free(fp);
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
    fp->walls = calloc((size_t)cJSON_GetArraySize(walls) + 1, sizeof(fp_wall_t));
    cJSON_ArrayForEach(e, walls)
    {
        fp_wall_t *w = &fp->walls[fp->n_walls];
        if (!get_xy(cJSON_GetObjectItemCaseSensitive(e, "a"), w->a) ||
            !get_xy(cJSON_GetObjectItemCaseSensitive(e, "b"), w->b)) continue;
        const cJSON *mat = cJSON_GetObjectItemCaseSensitive(e, "material");
        snprintf(w->material, sizeof(w->material), "%s", cJSON_IsString(mat) ? mat->valuestring : "");
        grow(fp, w->a);
        grow(fp, w->b);
        fp->n_walls++;
    }

    const cJSON *rooms = cJSON_GetObjectItemCaseSensitive(o, "rooms");
    fp->rooms = calloc((size_t)cJSON_GetArraySize(rooms) + 1, sizeof(fp_room_t));
    cJSON_ArrayForEach(e, rooms)
    {
        fp_room_t *r = &fp->rooms[fp->n_rooms];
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
    fp->points = calloc((size_t)cJSON_GetArraySize(pts) + 1, sizeof(fp_point_t));
    cJSON_ArrayForEach(e, pts)
    {
        fp_point_t *pt = &fp->points[fp->n_points];
        const cJSON *pos = cJSON_GetObjectItemCaseSensitive(e, "pos");
        if (!get_xy(pos, pt->pos)) continue;
        const cJSON *z = cJSON_GetArrayItem(pos, 2);
        pt->pos[2] = cJSON_IsNumber(z) ? z->valuedouble : 0;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(e, "id");
        snprintf(pt->id, sizeof(pt->id), "%s", cJSON_IsString(id) ? id->valuestring : "");
        grow(fp, pt->pos);
        fp->n_points++;
    }
    const cJSON *nodes = cJSON_GetObjectItemCaseSensitive(o, "nodes");
    fp->nodes = calloc((size_t)cJSON_GetArraySize(nodes) + 1, sizeof(fp_point_t));
    cJSON_ArrayForEach(e, nodes)
    {
        fp_point_t *pt = &fp->nodes[fp->n_nodes];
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
