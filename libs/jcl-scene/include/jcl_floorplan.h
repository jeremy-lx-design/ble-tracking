/*
 * floorplan.json: walls (segments), rooms (polygons), calibration points and
 * planned node positions, all in meters in the shared floorplan frame. See
 * docs/examples/. A bletrack-scene .scene.json loads too: walls are split at
 * doors, windows become glass, markers become nodes / calibration points.
 */
#ifndef BLETRACK_FLOORPLAN_H
#define BLETRACK_FLOORPLAN_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double a[2], b[2];
    char   material[24];
} jcl_fp_wall_t;

typedef struct {
    char    name[32];
    double *pts;       /* x0,y0,x1,y1,... */
    int     n;
} jcl_fp_room_t;

typedef struct {
    char   id[32];
    double pos[3];
} jcl_fp_point_t;

/* Furniture / obstacles (scene files): oriented box or cylinder. */
typedef struct {
    char   type[16];     /* bed, sofa, cabinet, appliance, ... */
    bool   cylinder;
    double center[3];    /* z = middle */
    double size[3];      /* w (along yaw), d, h; cylinder: diameter, -, h */
    double yaw;          /* degrees */
} jcl_fp_object_t;

typedef struct {
    jcl_fp_wall_t  *walls;
    int         n_walls;
    jcl_fp_room_t  *rooms;
    int         n_rooms;
    jcl_fp_point_t *points;
    int         n_points;
    jcl_fp_point_t *nodes;       /* planned node positions (markers from the scene editor) */
    int         n_nodes;
    jcl_fp_object_t *objects;
    int         n_objects;
    double      min[2], max[2];  /* bounding box */
    bool        loaded;
} jcl_floorplan_t;

bool jcl_fp_load(jcl_floorplan_t *fp, const char *path, char *err, int errcap);
void jcl_fp_free(jcl_floorplan_t *fp);

#ifdef __cplusplus
}
#endif

#endif
