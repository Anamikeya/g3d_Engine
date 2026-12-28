/* Polygon mesh used while modelling. Faces may have any number of corners and
   are counter-clockwise seen from outside. Triangles appear only on export. */
#ifndef G3D_MESH_H
#define G3D_MESH_H

#include "core.h"

#define G3D_MAX_FACES 500000

typedef struct { int vertex; g3d_vec2 uv; } g3d_corner;

/* Pieces with a fixed image, such as leaves and decals. Their UVs are never
   worked out again. Plants also get normals that ignore how each piece is
   turned, because evenly lit leaves look like one soft mass. */
typedef enum {
    G3D_CARD_NONE,
    G3D_CARD_FLAT,
    G3D_CARD_ROUND, /* normals point away from the middle of all round cards */
    G3D_CARD_UP
} g3d_card;

typedef struct {
    int first, count; /* range in corners */
    int material;     /* index in the scene, or -1 */
    int strip;        /* trim sheet strip in the scene, or -1 */
    g3d_vec3 along;   /* how a strip runs; zero follows the longest edge */
    int patch;        /* faces cut from one flat face share a number, so that strips run on; for cards, a
                         number per card; or 0 */
    int card;         /* g3d_card */
    bool selected;    /* what the last edit produced; the "last" selector */
} g3d_face;

typedef enum {
    G3D_UV_SMART,    /* charts packed without overlap */
    G3D_UV_BOX,      /* projected from six sides, tiling every `scale` metres */
    G3D_UV_PLANAR,   /* projected along `axis`, stretched to fill the texture */
    G3D_UV_CYLINDER, /* wrapped around Y */
    G3D_UV_IMPORTED  /* came with the model */
} g3d_uv_method;

/* Up to four joints that move a vertex, strongest first. The weights add up to
   255, or are all 0 for a vertex that follows the joints near it. */
typedef struct { uint8_t joint[4], weight[4]; } g3d_skin;

typedef struct {
    g3d_vec3 *verts;
    g3d_skin *skin; /* per vertex, or NULL if none was set */
    g3d_corner *corners;
    g3d_face *faces;
    int vert_count, vert_capacity, skin_capacity;
    int corner_count, corner_capacity;
    int face_count, face_capacity;
    float smooth_angle; /* edges sharper than this many degrees look hard */
    g3d_uv_method uv_method;
    float uv_scale;
    int uv_axis;
    bool uv_valid; /* false after an edit; g3d_mesh_update_uv recomputes */
} g3d_mesh;

/* A named band of a trim sheet. It repeats along U. */
typedef struct {
    char name[G3D_NAME_MAX];
    int material;
    float top, bottom; /* usable V range, inside the padding */
    float density;     /* most sheets per metre, so small faces stay even */
} g3d_strip;

/* Finds faces by their directed edges. */
typedef struct {
    int *corner_face;
    int *slots; /* corner index + 1 */
    unsigned mask;
    bool duplicates; /* two faces use an edge in the same direction */
} g3d_edges;

g3d_mesh g3d_mesh_new(void);
void g3d_mesh_free(g3d_mesh *mesh);
g3d_mesh g3d_mesh_clone(const g3d_mesh *mesh);
/* Gives every vertex room for weights of its own. */
void g3d_mesh_need_skin(g3d_mesh *mesh);
int g3d_mesh_vertex(g3d_mesh *mesh, g3d_vec3 position);
/* Copies the material and strip from `like`, which may be NULL. Repeated
   neighbouring vertices are dropped; returns -1 if under 3 remain. */
int g3d_mesh_face(g3d_mesh *mesh, const int *vertices, int count, const g3d_face *like);
void g3d_mesh_append(g3d_mesh *mesh, const g3d_mesh *other);
void g3d_mesh_remove_unused(g3d_mesh *mesh);
void g3d_mesh_flip(g3d_mesh *mesh);

/* Length is twice the face area. */
g3d_vec3 g3d_face_area_normal(const g3d_mesh *mesh, int face);
g3d_vec3 g3d_face_normal(const g3d_mesh *mesh, int face);
g3d_vec3 g3d_face_center(const g3d_mesh *mesh, int face);
g3d_bounds g3d_mesh_bounds(const g3d_mesh *mesh);
double g3d_mesh_volume(const g3d_mesh *mesh);
bool g3d_mesh_has_cards(const g3d_mesh *mesh);
/* The middle and half the size of the round cards; false without any. */
bool g3d_mesh_crown(const g3d_mesh *mesh, g3d_vec3 *center, g3d_vec3 *half);
/* One normal per corner, respecting smooth_angle. The caller frees it. */
g3d_vec3 *g3d_mesh_normals(const g3d_mesh *mesh);
typedef struct { double x, y; } g3d_point2;
/* Splits a counter-clockwise outline into count - 2 triangles. It may touch
   itself, as an outline that runs into a hole and back does. */
void g3d_polygon_triangulate(const g3d_point2 *points, int count, int *out);
/* Writes 3 * (count - 2) corner offsets. */
void g3d_face_triangulate(const g3d_mesh *mesh, int face, int *out);
int g3d_mesh_triangles(const g3d_mesh *mesh);

g3d_edges g3d_edges_new(const g3d_mesh *mesh);
void g3d_edges_free(g3d_edges *edges);
/* The corner where the edge starts, or -1. */
int g3d_edges_find(const g3d_edges *edges, const g3d_mesh *mesh, int from, int to);
int g3d_corner_next(const g3d_mesh *mesh, const g3d_edges *edges, int corner);
int g3d_corner_previous(const g3d_mesh *mesh, const g3d_edges *edges, int corner);

typedef struct {
    int open_edges, bad_edges, degenerate_faces, pieces;
    double volume;
} g3d_check;
g3d_check g3d_mesh_check(const g3d_mesh *mesh);

/* Shapes. All are centred on the origin unless they take coordinates. */
void g3d_shape_box(g3d_mesh *mesh, g3d_vec3 size);
void g3d_shape_plane(g3d_mesh *mesh, float width, float depth);
void g3d_shape_icosphere(g3d_mesh *mesh, float radius, int subdivisions);
void g3d_shape_torus(g3d_mesh *mesh, float radius, float thickness, int segments, int sides);
/* Revolves (radius, height) points around Y. With `loop` the last point joins
   the first, which makes a ring; otherwise open ends are capped. */
bool g3d_shape_lathe(g3d_mesh *mesh, const g3d_vec2 *profile, int count, int segments, bool loop);
/* Sweeps a circle along a path; one radius per point. */
bool g3d_shape_tube(g3d_mesh *mesh, const g3d_vec3 *path, const float *radii, int count, int sides);
/* Gives thickness along Z to a closed outline in the XY plane. */
bool g3d_shape_prism(g3d_mesh *mesh, const g3d_vec2 *outline, int count, float depth);

/* Edits. Those that work on faces use the `selected` flags as input, and leave
   the resulting faces selected. */
int g3d_extrude(g3d_mesh *mesh, float distance, const g3d_vec3 *direction, float scale);
bool g3d_inset(g3d_mesh *mesh, float amount, float depth);
/* Cuts the edges sharper than `angle` that touch a selected face. Shrinks
   `amount` until it fits, and writes back the amount used. */
bool g3d_bevel(g3d_mesh *mesh, float *amount, float angle);
bool g3d_subdivide(g3d_mesh *mesh, bool smooth);
void g3d_delete_selected(g3d_mesh *mesh);
void g3d_mirror(g3d_mesh *mesh, int axis, float offset);
void g3d_taper(g3d_mesh *mesh, int axis, float factor);
void g3d_twist(g3d_mesh *mesh, int axis, float degrees);
void g3d_roughen(g3d_mesh *mesh, float amount, float size, int seed);

typedef enum { G3D_SUBTRACT, G3D_UNION, G3D_INTERSECT } g3d_boolean_type;
/* Cuts or joins closed meshes. The result replaces `a`, with the faces that
   came from `b` selected. On failure nothing changes. For a union, `b` may be
   NULL, to join the overlapping pieces of `a` itself. */
bool g3d_boolean(g3d_mesh *a, const g3d_mesh *b, g3d_boolean_type type);

/* Recomputes UVs if an edit made them out of date. */
void g3d_mesh_update_uv(g3d_mesh *mesh, const g3d_strip *strips);

#endif
