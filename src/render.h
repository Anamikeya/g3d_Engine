/* Software renderer for previews: no window and no graphics card. */
#ifndef G3D_RENDER_H
#define G3D_RENDER_H

#include "model.h"

typedef enum { G3D_SHADED, G3D_WIREFRAME, G3D_UV_CHECKER, G3D_NORMALS, G3D_DENSITY, G3D_WEIGHTS } g3d_render_mode;

typedef struct {
    int size; /* width and height in pixels */
    g3d_render_mode mode;
    float azimuth, elevation; /* camera position in degrees; 0, 0 is the front */
    float zoom;               /* 1 fits the model */
    const g3d_mesh *overlay;  /* drawn as green lines, for collision; or NULL */
    const g3d_mesh *bones;    /* the same in orange */
    g3d_vec3 center;          /* what to look at, so that several images can match */
    float radius;             /* 0 to fit the model */
} g3d_view;

/* Looks at everything in these models together. */
void g3d_view_fit(g3d_view *view, const g3d_model *models, int count);

/* Draws into a square of an RGB image. */
void g3d_render(const g3d_model *model, const g3d_scene *scene, const g3d_view *view, uint8_t *image, int stride);

#endif
