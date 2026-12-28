/* Shared basics: vector maths, memory, error reporting, files. */
#ifndef G3D_CORE_H
#define G3D_CORE_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define G3D_VERSION "0.1.0"
#define G3D_PI 3.14159265358979323846f
#define G3D_NAME_MAX 64

typedef struct { float x, y; } g3d_vec2;
typedef struct { float x, y, z; } g3d_vec3;

static inline g3d_vec2 g3d_v2(float x, float y) { g3d_vec2 v = { x, y }; return v; }
static inline g3d_vec3 g3d_v3(float x, float y, float z) { g3d_vec3 v = { x, y, z }; return v; }
static inline g3d_vec3 g3d_add(g3d_vec3 a, g3d_vec3 b) { return g3d_v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline g3d_vec3 g3d_sub(g3d_vec3 a, g3d_vec3 b) { return g3d_v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline g3d_vec3 g3d_mul(g3d_vec3 a, float s) { return g3d_v3(a.x * s, a.y * s, a.z * s); }
static inline float g3d_dot(g3d_vec3 a, g3d_vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline g3d_vec3 g3d_cross(g3d_vec3 a, g3d_vec3 b)
{
    return g3d_v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static inline float g3d_length(g3d_vec3 a) { return sqrtf(g3d_dot(a, a)); }
/* Returns the zero vector when the input has no direction. */
static inline g3d_vec3 g3d_normalize(g3d_vec3 a)
{
    float len = g3d_length(a);
    return len > 1e-20f ? g3d_mul(a, 1.0f / len) : g3d_v3(0, 0, 0);
}
static inline g3d_vec3 g3d_lerp(g3d_vec3 a, g3d_vec3 b, float t) { return g3d_add(a, g3d_mul(g3d_sub(b, a), t)); }
static inline float g3d_clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float g3d_radians(float degrees) { return degrees * (G3D_PI / 180.0f); }
static inline float g3d_axis(g3d_vec3 v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

/* Rotation by Euler angles in degrees, applied around X, then Y, then Z. */
g3d_vec3 g3d_rotate(g3d_vec3 v, g3d_vec3 degrees);

/* Rotations as unit quaternions, which blend without surprises. */
typedef struct { float x, y, z, w; } g3d_quat;
g3d_quat g3d_quat_from_degrees(g3d_vec3 degrees);
g3d_quat g3d_quat_between(g3d_vec3 from, g3d_vec3 to); /* the shortest way */
g3d_quat g3d_quat_mul(g3d_quat a, g3d_quat b);         /* b first */
g3d_quat g3d_quat_inverse(g3d_quat q);
g3d_quat g3d_quat_normalize(g3d_quat q);
g3d_quat g3d_quat_blend(g3d_quat a, g3d_quat b, float t);
float g3d_quat_angle(g3d_quat a, g3d_quat b); /* degrees from one to the other */
g3d_vec3 g3d_quat_rotate(g3d_quat q, g3d_vec3 v);

/* Smooth noise in [-1, 1], identical on every platform for the same seed. */
float g3d_noise(g3d_vec3 p, int seed);
uint32_t g3d_hash(uint32_t x);

typedef struct { g3d_vec3 min, max; } g3d_bounds;
g3d_bounds g3d_bounds_empty(void);
void g3d_bounds_add(g3d_bounds *b, g3d_vec3 p);

/* Allocation never returns NULL: running out of memory ends the program. */
void *g3d_alloc(size_t count, size_t size); /* zeroed */
void *g3d_copy(const void *source, size_t count, size_t size);
/* Makes room for `needed` elements in a growable array. */
void g3d_reserve(void **array, int *capacity, int needed, size_t size);
#define G3D_RESERVE(array, capacity, needed) \
    g3d_reserve((void **)&(array), &(capacity), (needed), sizeof *(array))

/* Records why an operation failed, and returns false so callers can
   `return g3d_fail(...)`. */
bool g3d_fail(const char *format, ...);
const char *g3d_error(void);

/* The result has a terminating zero that `size` does not count. */
bool g3d_read_file(const char *path, uint8_t **data, size_t *size);
/* Creates missing folders on the way. */
bool g3d_write_file(const char *path, const void *data, size_t size);
/* True when a relative path cannot lead out of its folder. */
bool g3d_path_is_inside(const char *path);

#endif
