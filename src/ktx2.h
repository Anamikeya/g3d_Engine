/* KTX2 textures, which phones keep compressed in memory. The only part in C++,
   because the library for it has no C interface. */
#ifndef G3D_KTX2_H
#define G3D_KTX2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { const uint8_t *pixels; int width, height; } g3d_ktx2_level;

typedef struct {
    bool srgb;  /* colours, as opposed to normals and roughness */
    bool fine;  /* UASTC: 4 times the size of ETC1S, for normal maps */
    bool alpha;
} g3d_ktx2_options;

/* Takes RGBA levels from the largest down. The caller frees the result.
   Returns NULL if it cannot be done. */
uint8_t *g3d_ktx2_encode(const g3d_ktx2_level *levels, int count, g3d_ktx2_options options, size_t *size);
/* The largest level as RGBA, or NULL if the data is damaged, not of these kinds,
   or larger than `limit`. */
uint8_t *g3d_ktx2_decode(const uint8_t *data, size_t size, int limit, int *width, int *height);

#ifdef __cplusplus
}
#endif

#endif
