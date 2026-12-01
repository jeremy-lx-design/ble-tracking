/* Scene model (scene.json): walls with openings, objects, markers. */
#pragma once

#include <stdbool.h>

#define SC_ID 32

typedef struct {
    char   type[12];       /* door | window | opening */
    double from, to;       /* along the wall from a, m */
    double bottom, top;    /* height, m */
} sc_opening_t;

typedef struct {
    char          id[SC_ID];
    double        a[2], b[2];
    double        thickness, height;
    char          material[16];
    int           sides;
    sc_opening_t *ops;
    int           n_ops;
} sc_wall_t;

typedef enum { SC_BOX = 0, SC_CYLINDER = 1 } sc_shape_t;

typedef struct {
    char       id[SC_ID];
    char       type[16];
    char       name[32];
    sc_shape_t shape;
    double     center[3];  /* z = middle of the object */
    double     size[3];    /* w (along yaw), d, h */
    double     yaw;        /* degrees */
} sc_object_t;

typedef struct {
    char   id[SC_ID];      /* calibration point id, or node id / name */
    char   kind[16];       /* calibration | node */
    double pos[3];
} sc_marker_t;

typedef struct {
    sc_wall_t   *walls;
    int          n_walls, cap_walls;
    sc_object_t *objs;
    int          n_objs, cap_objs;
    sc_marker_t *marks;
    int          n_marks, cap_marks;
    double       ceiling;
    char         mesh[256];      /* source mesh file name (relative to the scene) */
    double       T[16];          /* mesh -> scene transform, row-major */
    bool         has_T;
    char         path[512];
    int          next_id;
} scene_t;

void scene_init(scene_t *s);
void scene_free(scene_t *s);

bool scene_load(scene_t *s, const char *path, char *err, int cap);
bool scene_save(const scene_t *s, const char *path, char *err, int cap);
/* 2D floorplan for the app / positioning. */
bool scene_export_floorplan(const scene_t *s, const char *path, char *err, int cap);

/* Serialize / restore (undo snapshots). Caller frees the string. */
char *scene_to_string(const scene_t *s);
bool  scene_from_string(scene_t *s, const char *json);

sc_wall_t   *scene_add_wall(scene_t *s);
sc_object_t *scene_add_object(scene_t *s);
sc_marker_t *scene_add_marker(scene_t *s);
void scene_delete_wall(scene_t *s, int i);
void scene_delete_object(scene_t *s, int i);
void scene_delete_marker(scene_t *s, int i);
void scene_wall_add_opening(sc_wall_t *w, const char *type, double from, double to);
void scene_wall_delete_opening(sc_wall_t *w, int i);

/* Bounds of everything in the plan (x0, y0, x1, y1). */
void scene_bounds(const scene_t *s, double b[4]);

extern const char *const SC_OBJECT_TYPES[];
extern const int SC_N_OBJECT_TYPES;
extern const char *const SC_MATERIALS[];
extern const int SC_N_MATERIALS;
