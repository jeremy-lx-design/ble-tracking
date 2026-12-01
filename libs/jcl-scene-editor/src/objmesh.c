#include "objmesh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#define strtok_r strtok_s
#endif

void objmesh_free(objmesh_t *m)
{
    free(m->tri);
    m->tri = NULL;
    m->n_tri = 0;
}

static int parse_index(const char *tok, int nv)
{
    int i = atoi(tok); /* "12", "12/3", "12/3/4", "12//4" */
    return i < 0 ? nv + i : i - 1;
}

bool objmesh_load(objmesh_t *m, const char *path, const double *T, char *err, int cap)
{
    objmesh_free(m);
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, cap, "can't open %s", path);
        return false;
    }
    float *v = NULL;
    int nv = 0, cv = 0, ct = 0;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == 'v' && line[1] == ' ') {
            double x, y, z;
            if (sscanf(line + 2, "%lf %lf %lf", &x, &y, &z) != 3) continue;
            if (nv == cv) {
                cv = cv ? cv * 2 : 65536;
                v = realloc(v, sizeof(float) * 3 * (size_t)cv);
            }
            double p[3] = { x, y, z };
            if (T) {
                for (int r = 0; r < 3; r++) {
                    p[r] = T[r * 4] * x + T[r * 4 + 1] * y + T[r * 4 + 2] * z + T[r * 4 + 3];
                }
            }
            v[nv * 3] = (float)p[0];
            v[nv * 3 + 1] = (float)p[1];
            v[nv * 3 + 2] = (float)p[2];
            nv++;
        } else if (line[0] == 'f' && line[1] == ' ') {
            int idx[32], n = 0;
            char *save = NULL;
            for (char *tok = strtok_r(line + 2, " \t\r\n", &save); tok && n < 32;
                 tok = strtok_r(NULL, " \t\r\n", &save)) {
                idx[n++] = parse_index(tok, nv);
            }
            for (int k = 1; k + 1 < n; k++) { /* fan triangulation */
                int a = idx[0], b = idx[k], c = idx[k + 1];
                if (a < 0 || b < 0 || c < 0 || a >= nv || b >= nv || c >= nv) continue;
                if (m->n_tri == ct) {
                    ct = ct ? ct * 2 : 65536;
                    m->tri = realloc(m->tri, sizeof(float) * 9 * (size_t)ct);
                }
                float *t = m->tri + 9 * m->n_tri++;
                memcpy(t, v + a * 3, 12);
                memcpy(t + 3, v + b * 3, 12);
                memcpy(t + 6, v + c * 3, 12);
            }
        }
    }
    fclose(f);
    free(v);
    if (!m->n_tri) {
        snprintf(err, cap, "no triangles in %s", path);
        return false;
    }
    return true;
}
