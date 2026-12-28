/* Reading a material at one point, shared by the preview renderer and baking. */
#ifndef G3D_SURFACE_H
#define G3D_SURFACE_H

#include "model.h"

typedef struct {
    float color[3], alpha, metallic, roughness, occlusion, emissive[3]; /* linear */
    g3d_vec3 normal;
} g3d_sample;

/* Everything except the normal. Material -1 is plain grey. */
void g3d_sample_material(const g3d_scene *scene, int material, g3d_vec2 uv, g3d_sample *out);
/* The normal at a point of a part, given its weights in the triangle, with
   the material's normal map applied when `detail` is set. */
g3d_vec3 g3d_sample_normal(const g3d_scene *scene, const g3d_part *part, const unsigned index[3], const float weights[3],
                           g3d_vec2 uv, bool detail);

#endif
