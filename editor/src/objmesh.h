#pragma once

#include <stdbool.h>

/* Triangle soup: 9 floats per triangle (3 vertices xyz), in scene coordinates. */
typedef struct {
    float *tri;
    int    n_tri;
} objmesh_t;

/* Load an OBJ (v / f only) and apply T (row-major 4x4) if non-NULL. */
bool objmesh_load(objmesh_t *m, const char *path, const double *T, char *err, int cap);
void objmesh_free(objmesh_t *m);
