/* Casting rays to move detail and soft shadows into textures and vertices. */
#ifndef G3D_BAKE_H
#define G3D_BAKE_H

#include "model.h"

typedef struct {
    int size;       /* pixels */
    float distance; /* how far the detailed surface may lie from the simple one */
    int samples;    /* rays per point for shadows and wear */
    float shadow, shadow_reach; /* strength, and how far apart surfaces can be to darken each other */
    float wear, dirt;           /* 0 to 1 */
    float edge;                 /* width of the wear on edges */
    bool own_wear_color; /* a brighter version of each material, instead of the three values below */
    uint32_t wear_color, dirt_color;
    float wear_metallic, wear_roughness;
    int seed;
} g3d_bake_options;

/* Writes the look of `high` into images for the UVs of `low`, which must not
   overlap. `missed` is the share of the surface where no detail was found. */
void g3d_bake(const g3d_scene *scene, const g3d_model *low, const g3d_model *high, const g3d_bake_options *options,
              const char *name, g3d_image *out[G3D_SET_COUNT], float *missed);

/* Darkens vertices that other surfaces shield from light. */
void g3d_shade_vertices(const g3d_scene *scene, g3d_model *model, float strength, float reach);

/* Draws a model from four sides into one set of images, and adds these and a
   material to the scene. The result is two crossed flat pictures that stand in
   for the model far away. Names must be new. */
g3d_model g3d_far_picture(g3d_scene *scene, const g3d_model *model, const char *name, int size);

#endif
