/* Flat pieces with see-through images: plants scattered over a shape, and
   decals laid on a surface. */
#ifndef G3D_CARDS_H
#define G3D_CARDS_H

#include "scene.h"

typedef enum { G3D_CROWN, G3D_STAND, G3D_LIE, G3D_BRANCH } g3d_card_place;

typedef struct {
    g3d_card_place place;
    int material, cells; /* drawings along each side of its image */
    int count, seed;
    int first, last;     /* the drawings to use; last 0 takes all */
    float size, vary;    /* metres, and how much sizes differ, 0 to 1 */
} g3d_scatter;

/* Adds cards on the selected faces of `on` to `out`. `empty` is the see-through
   share of their area. */
bool g3d_scatter_cards(const g3d_scene *scene, const g3d_mesh *on, const g3d_scatter *options, g3d_mesh *out, float *empty);

typedef struct {
    g3d_vec3 at;         /* near the surface */
    const g3d_vec3 *direction; /* the way the decal faces; NULL takes the nearest face */
    float width, height, turn, depth, offset;
    g3d_vec2 uv_min, uv_max;
    int material;
} g3d_decal;

/* Copies the part of the surface under the decal, and raises it a little. */
bool g3d_lay_decal(const g3d_mesh *on, const g3d_decal *options, g3d_mesh *out);

/* See-through share of the image area inside some triangles, three UVs each. */
float g3d_empty_share(const g3d_image *image, float cutoff, const g3d_vec2 *uvs, int triangles);

/* Moves the cards of a mesh to `cards`, keeping only a share of them, made
   larger to cover the same area. */
void g3d_take_cards(g3d_mesh *mesh, float share, g3d_mesh *cards);

#endif
