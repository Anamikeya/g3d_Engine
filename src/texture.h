/* Images. They never change once made, so copies of a scene share them. */
#ifndef G3D_TEXTURE_H
#define G3D_TEXTURE_H

#include "core.h"

#define G3D_MAX_IMAGE_SIZE 8192

typedef struct {
    char name[G3D_NAME_MAX];
    int width, height;
    uint8_t *pixels; /* RGBA, top row first */
    uint8_t *file;   /* the PNG or JPEG it was loaded from, or NULL */
    size_t file_size;
    bool jpeg;
    int references;
} g3d_image;

typedef enum {
    G3D_ROUGH,  /* stone, plaster, rust, soil */
    G3D_PLANKS, /* boards with grain along U */
    G3D_BRICKS,
    G3D_METAL,  /* fine scratches along U */
    G3D_CHECKER,
    G3D_GRADIENT,
    G3D_BARK,   /* ridges along V, because trunks stand up */
    G3D_WOOD    /* grain along U, without joints */
} g3d_pattern;

/* A generated surface. Colours are 0xRRGGBB. */
typedef struct {
    g3d_pattern pattern;
    uint32_t color, color2; /* raised and clean parts; recessed and dirty parts */
    float roughness, metallic;
    float bump;             /* 0 is flat, 1 is strong */
    int repeat;             /* cells across V */
    int seed;
    float patches;          /* share covered by rust, moss or flaked paint, 0 to 1 */
    uint32_t patch_color;
    float height;           /* share of the sheet, when used as a strip */
} g3d_surface;

enum { G3D_SET_COLOR, G3D_SET_NORMAL, G3D_SET_SURFACE, G3D_SET_COUNT };

/* Empty space kept around a strip, so that shrunken textures do not mix. */
#define G3D_STRIP_PADDING (1.0f / 128.0f)

/* PNG, JPEG or KTX2. */
bool g3d_image_decode(const uint8_t *data, size_t size, const char *name, g3d_image **out);
/* Three empty images, named after the set. */
void g3d_image_set(const char *name, int size, g3d_image *out[G3D_SET_COUNT]);
/* Draws the surfaces below each other as matching colour, normal and
   occlusion-roughness-metallic images. One surface fills and tiles the sheet;
   several tile along U only. */
void g3d_surface_images(const char *name, const g3d_surface *surfaces, int count, int size,
                        g3d_image *out[G3D_SET_COUNT]);
g3d_image *g3d_image_retain(g3d_image *image);
void g3d_image_release(g3d_image *image);
/* Encoded bytes with both sides a power of two no larger than `limit`. The
   original file is kept when it already qualifies. */
bool g3d_image_encode(const g3d_image *image, int limit, uint8_t **data, size_t *size, int *width, int *height);
/* The same as KTX2 with all smaller versions, which stays compressed on phones.
   `normals` are kept more exactly. `alpha` tells if it got any see-through
   parts. */
bool g3d_image_encode_ktx2(const g3d_image *image, int limit, bool srgb, bool normals, uint8_t **data, size_t *size, int *width,
                           int *height, bool *alpha);
bool g3d_png_encode(const uint8_t *pixels, int width, int height, int channels, uint8_t **data, size_t *size);

#endif
