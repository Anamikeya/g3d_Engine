#include "core.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define make_folder(path) _mkdir(path)
#else
#include <sys/stat.h>
#define make_folder(path) mkdir(path, 0777)
#endif

static char last_error[512];

bool g3d_fail(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(last_error, sizeof last_error, format, args);
    va_end(args);
    return false;
}

const char *g3d_error(void) { return last_error; }

static void *checked(void *memory)
{
    if (!memory) {
        fprintf(stderr, "g3d: out of memory\n");
        exit(70);
    }
    return memory;
}

void *g3d_alloc(size_t count, size_t size)
{
    return checked(calloc(count ? count : 1, size ? size : 1));
}

void *g3d_copy(const void *source, size_t count, size_t size)
{
    void *copy = g3d_alloc(count, size);
    if (count && size)
        memcpy(copy, source, count * size);
    return copy;
}

void g3d_reserve(void **array, int *capacity, int needed, size_t size)
{
    if (needed >= 0 && needed <= *capacity)
        return;
    int grown = *capacity < 16 ? 16 : *capacity > INT_MAX / 2 ? INT_MAX : *capacity * 2;
    if (grown < needed)
        grown = needed;
    if (needed < 0 || (size_t)grown > SIZE_MAX / size)
        checked(NULL);
    *array = checked(realloc(*array, (size_t)grown * size));
    *capacity = grown;
}

g3d_vec3 g3d_rotate(g3d_vec3 v, g3d_vec3 degrees)
{
    float c = cosf(g3d_radians(degrees.x)), s = sinf(g3d_radians(degrees.x));
    v = g3d_v3(v.x, c * v.y - s * v.z, s * v.y + c * v.z);
    c = cosf(g3d_radians(degrees.y)), s = sinf(g3d_radians(degrees.y));
    v = g3d_v3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
    c = cosf(g3d_radians(degrees.z)), s = sinf(g3d_radians(degrees.z));
    return g3d_v3(c * v.x - s * v.y, s * v.x + c * v.y, v.z);
}

g3d_quat g3d_quat_mul(g3d_quat a, g3d_quat b)
{
    g3d_quat q = { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                   a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
    return q;
}

g3d_quat g3d_quat_inverse(g3d_quat q)
{
    g3d_quat out = { -q.x, -q.y, -q.z, q.w };
    return out;
}

g3d_quat g3d_quat_normalize(g3d_quat q)
{
    float length = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    g3d_quat none = { 0, 0, 0, 1 }, out = { q.x / length, q.y / length, q.z / length, q.w / length };
    return length > 1e-10f && isfinite(length) ? out : none;
}

g3d_quat g3d_quat_from_degrees(g3d_vec3 degrees)
{
    float x = g3d_radians(degrees.x) / 2, y = g3d_radians(degrees.y) / 2, z = g3d_radians(degrees.z) / 2;
    g3d_quat about_x = { sinf(x), 0, 0, cosf(x) }, about_y = { 0, sinf(y), 0, cosf(y) }, about_z = { 0, 0, sinf(z), cosf(z) };
    return g3d_quat_mul(about_z, g3d_quat_mul(about_y, about_x));
}

g3d_quat g3d_quat_between(g3d_vec3 from, g3d_vec3 to)
{
    from = g3d_normalize(from);
    to = g3d_normalize(to);
    float along = g3d_dot(from, to);
    g3d_vec3 axis = g3d_cross(from, to);
    if (along < -0.9999f) { /* opposite: any axis across will do */
        axis = g3d_normalize(g3d_cross(from, fabsf(from.x) < 0.7f ? g3d_v3(1, 0, 0) : g3d_v3(0, 1, 0)));
        along = -1;
    }
    g3d_quat q = { axis.x, axis.y, axis.z, 1 + along };
    return g3d_quat_normalize(q);
}

g3d_quat g3d_quat_blend(g3d_quat a, g3d_quat b, float t)
{
    float along = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w, side = along < 0 ? -1.0f : 1.0f;
    float angle = acosf(g3d_clamp(fabsf(along), 0, 1)), from = 1 - t, to = t;
    if (angle > 1e-3f) {
        from = sinf((1 - t) * angle) / sinf(angle);
        to = sinf(t * angle) / sinf(angle);
    }
    to *= side;
    g3d_quat q = { from * a.x + to * b.x, from * a.y + to * b.y, from * a.z + to * b.z, from * a.w + to * b.w };
    return g3d_quat_normalize(q);
}

float g3d_quat_angle(g3d_quat a, g3d_quat b)
{
    g3d_quat d = g3d_quat_mul(g3d_quat_inverse(a), b);
    return 2 * atan2f(sqrtf(d.x * d.x + d.y * d.y + d.z * d.z), fabsf(d.w)) * (180 / G3D_PI);
}

g3d_vec3 g3d_quat_rotate(g3d_quat q, g3d_vec3 v)
{
    g3d_vec3 u = { q.x, q.y, q.z }, t = g3d_mul(g3d_cross(u, v), 2);
    return g3d_add(v, g3d_add(g3d_mul(t, q.w), g3d_cross(u, t)));
}

uint32_t g3d_hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    return x ^ (x >> 16);
}

static float lattice(int x, int y, int z, int seed)
{
    uint32_t h = g3d_hash((uint32_t)seed);
    h = g3d_hash(h ^ (uint32_t)x);
    h = g3d_hash(h ^ (uint32_t)y);
    h = g3d_hash(h ^ (uint32_t)z);
    return (float)(h >> 8) / 8388607.5f - 1.0f;
}

float g3d_noise(g3d_vec3 p, int seed)
{
    float fx = floorf(p.x), fy = floorf(p.y), fz = floorf(p.z);
    int x = (int)fx, y = (int)fy, z = (int)fz;
    float u = p.x - fx, v = p.y - fy, w = p.z - fz;
    u = u * u * (3 - 2 * u);
    v = v * v * (3 - 2 * v);
    w = w * w * (3 - 2 * w);
    float sum = 0;
    for (int i = 0; i < 8; i++) {
        int dx = i & 1, dy = i >> 1 & 1, dz = i >> 2 & 1;
        sum += (dx ? u : 1 - u) * (dy ? v : 1 - v) * (dz ? w : 1 - w) * lattice(x + dx, y + dy, z + dz, seed);
    }
    return sum;
}

g3d_bounds g3d_bounds_empty(void)
{
    g3d_bounds b = { { FLT_MAX, FLT_MAX, FLT_MAX }, { -FLT_MAX, -FLT_MAX, -FLT_MAX } };
    return b;
}

void g3d_bounds_add(g3d_bounds *b, g3d_vec3 p)
{
    b->min = g3d_v3(fminf(b->min.x, p.x), fminf(b->min.y, p.y), fminf(b->min.z, p.z));
    b->max = g3d_v3(fmaxf(b->max.x, p.x), fmaxf(b->max.y, p.y), fmaxf(b->max.z, p.z));
}

bool g3d_read_file(const char *path, uint8_t **data, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return g3d_fail("cannot open '%s': %s", path, strerror(errno));
    size_t used = 0, capacity = 1 << 16;
    uint8_t *buffer = g3d_alloc(capacity, 1);
    for (;;) {
        used += fread(buffer + used, 1, capacity - used - 1, file);
        if (used < capacity - 1)
            break;
        capacity *= 2;
        buffer = checked(realloc(buffer, capacity));
    }
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        free(buffer);
        return g3d_fail("cannot read '%s'", path);
    }
    buffer[used] = 0;
    *data = buffer;
    *size = used;
    return true;
}

bool g3d_write_file(const char *path, const void *data, size_t size)
{
    size_t length = strlen(path);
    char *folder = g3d_copy(path, length + 1, 1);
    for (size_t i = 1; i < length; i++)
        if (path[i] == '/' || path[i] == '\\') {
            folder[i] = 0;
            make_folder(folder); /* a real problem shows up in fopen below */
            folder[i] = path[i];
        }
    free(folder);
    FILE *file = fopen(path, "wb");
    if (!file)
        return g3d_fail("cannot write '%s': %s", path, strerror(errno));
    bool ok = fwrite(data, 1, size, file) == size;
    ok = fclose(file) == 0 && ok;
    return ok || g3d_fail("cannot write '%s': the disk may be full", path);
}

bool g3d_path_is_inside(const char *path)
{
    if (*path == '/' || *path == '\\' || strchr(path, ':'))
        return false;
    for (const char *p = path; *p;) {
        size_t length = strcspn(p, "/\\");
        /* Windows ignores trailing dots and spaces, so ".. " is ".." too. */
        if (length >= 2 && p[0] == '.' && p[1] == '.' && strspn(p, ". ") >= length)
            return false;
        p += length;
        p += *p != 0;
    }
    return true;
}
