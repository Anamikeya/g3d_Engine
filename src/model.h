/* Triangles made from the scene, for rendering and export. */
#ifndef G3D_MODEL_H
#define G3D_MODEL_H

#include "skeleton.h"

typedef struct {
    g3d_vec3 position, normal;
    g3d_vec2 uv;
    float tangent[4]; /* zero unless the material has a normal map */
    float shade;      /* baked soft shadow, 1 where there is none */
    g3d_skin skin;    /* no weights if the object has no skeleton */
} g3d_vertex;

enum { G3D_EDGE_AB = 1, G3D_EDGE_BC = 2, G3D_EDGE_CA = 4, G3D_TRI_SELECTED = 8 };

/* One draw call. */
typedef struct {
    int material; /* index in the scene, or -1 */
    g3d_vertex *vertices;
    unsigned *indices;
    int vertex_count, index_count;
    /* Per triangle: which sides are real polygon edges, and if the face is
       selected. NULL after simplifying or optimising. */
    uint8_t *flags;
} g3d_part;

typedef struct { g3d_part *parts; int part_count; } g3d_model;

/* Updates UVs that are out of date first. `use` has a flag per object, and
   NULL means all of them. */
g3d_model g3d_model_new(g3d_scene *scene, const bool *use);
void g3d_model_free(g3d_model *model);
g3d_model g3d_model_clone(const g3d_model *model);
int g3d_model_triangles(const g3d_model *model);
int g3d_model_vertices(const g3d_model *model);
g3d_bounds g3d_model_bounds(const g3d_model *model);
/* Works out tangents the way every normal map tool does (MikkTSpace). Needs a
   model straight from g3d_model_new. */
void g3d_part_tangents(g3d_part *part);
/* Shares equal vertices and orders the data for the graphics chip. */
void g3d_model_optimize(g3d_model *model);
/* A version with fewer triangles, optimised. May stop above the target when
   going lower would move the surface by more than `max_error`, a fraction of
   the model's size. */
g3d_model g3d_model_reduced(g3d_scene *scene, const bool *use, int triangles, float max_error, float *error);

/* Moves the model from its rest pose, with a matrix per joint. */
void g3d_model_pose(g3d_model *model, const g3d_matrix *joints);

/* A closed, convex mesh around the points, with at most 26 corners. */
bool g3d_convex_hull(const g3d_vec3 *points, int count, g3d_mesh *out);

#endif
