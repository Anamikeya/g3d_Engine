/* Drawing see-through images: leaves, needles, grass, cracks, stains, markings. */
#ifndef G3D_CUTOUT_H
#define G3D_CUTOUT_H

#include "texture.h"

typedef enum { G3D_LEAVES, G3D_NEEDLES, G3D_GRASS, G3D_CRACKS, G3D_STAIN, G3D_STRIPES, G3D_ARROW } g3d_cutout_pattern;

typedef struct {
    g3d_cutout_pattern pattern;
    uint32_t color, color2;
    float roughness;
    float wear; /* paint that has come off stripes and arrows */
    int seed;
    bool mixed;               /* the lower half of the image holds other plants */
    g3d_cutout_pattern other;
    uint32_t other_color, other_color2;
} g3d_cutout;

/* Different drawings along each side of the image: 2 for plants, 1 for others. */
int g3d_cutout_cells(g3d_cutout_pattern pattern);
/* The drawings start at the middle of the bottom of their cell. */
void g3d_cutout_images(const char *name, const g3d_cutout *options, int size, g3d_image *out[G3D_SET_COUNT]);

#endif
