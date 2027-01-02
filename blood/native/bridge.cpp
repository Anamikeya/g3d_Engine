// What the Blood code needs from the C and C++ libraries in third_party/, with
// every list passed as a pointer and a length.
#include "meshoptimizer.h"
#include "mikktspace.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#define API extern "C"

// ---- Meshes ----

API void g3dn_optimize_cache(uint32_t *indices, size_t count, size_t vertices)
{
    meshopt_optimizeVertexCache(indices, indices, count, vertices);
}

// `lock` holds flags per vertex. `extra` may be empty; `weights` has one value
// per number in it. Returns how many indices were written to `out`.
API size_t g3dn_simplify(uint32_t *out, size_t, const uint32_t *indices, size_t count, const float *positions, size_t floats,
                         const float *extra, size_t, const float *weights, size_t, size_t per_vertex, const uint8_t *lock, size_t,
                         size_t target, float max_error, uint32_t options, float *reached)
{
    return meshopt_simplifyWithAttributes(out, indices, count, positions, floats / 3, 3 * sizeof(float),
                                          per_vertex ? extra : nullptr, per_vertex * sizeof(float),
                                          per_vertex ? weights : nullptr, per_vertex, lock, target, max_error, options, reached);
}

// ---- Compressed meshes ----

API size_t g3dn_vertex_bound(size_t count, size_t stride) { return meshopt_encodeVertexBufferBound(count, stride); }
API size_t g3dn_index_bound(size_t count, size_t vertices) { return meshopt_encodeIndexBufferBound(count, vertices); }

// Version 0, because the glTF extension demands it.
API size_t g3dn_encode_vertices(uint8_t *out, size_t room, const uint8_t *data, size_t size, size_t stride)
{
    return meshopt_encodeVertexBufferLevel(out, room, data, size / stride, stride, 2, 0);
}

API size_t g3dn_encode_indices(uint8_t *out, size_t room, const uint32_t *indices, size_t count)
{
    return meshopt_encodeIndexBuffer(out, room, indices, count);
}

// Directions of 4 numbers to 4 bytes, and pairs of numbers to 8 bytes.
API void g3dn_filter_directions(uint8_t *out, size_t, const float *data, size_t count)
{
    meshopt_encodeFilterOct(out, count / 4, 4, 8, data);
}
API void g3dn_filter_pairs(uint8_t *out, size_t, const float *data, size_t count)
{
    meshopt_encodeFilterExp(out, count / 2, 8, 17, data, meshopt_EncodeExpSeparate);
}

// `mode`: 0 vertices, 1 triangles, 2 other indices. `filter`: 0 none,
// 1 directions, 2 turns, 3 numbers. Sizes must have been checked. Returns 0 if
// the data is damaged.
API uint32_t g3dn_unpack(uint8_t *out, size_t room, const uint8_t *data, size_t size, size_t stride, uint32_t mode, uint32_t filter)
{
    size_t count = room / stride;
    int failed = mode == 0   ? meshopt_decodeVertexBuffer(out, count, stride, data, size)
                 : mode == 1 ? meshopt_decodeIndexBuffer(out, count, stride, data, size)
                             : meshopt_decodeIndexSequence(out, count, stride, data, size);
    if (failed)
        return 0;
    if (filter == 1)
        meshopt_decodeFilterOct(out, count, stride);
    else if (filter == 2)
        meshopt_decodeFilterQuat(out, count, stride);
    else if (filter == 3)
        meshopt_decodeFilterExp(out, count, stride);
    return 1;
}

// ---- Tangents ----

// Every corner has its own 8 numbers: position, normal and UV.
struct tangent_job { const float *corners; size_t count; float *out; };

static tangent_job *job(const SMikkTSpaceContext *c) { return static_cast<tangent_job *>(c->m_pUserData); }
static int job_faces(const SMikkTSpaceContext *c) { return (int)(job(c)->count / 24); }
static int job_sides(const SMikkTSpaceContext *, int) { return 3; }
static void job_position(const SMikkTSpaceContext *c, float *to, int f, int i) { memcpy(to, job(c)->corners + 8 * (3 * f + i), 12); }
static void job_normal(const SMikkTSpaceContext *c, float *to, int f, int i) { memcpy(to, job(c)->corners + 8 * (3 * f + i) + 3, 12); }
static void job_uv(const SMikkTSpaceContext *c, float *to, int f, int i) { memcpy(to, job(c)->corners + 8 * (3 * f + i) + 6, 8); }
static void job_store(const SMikkTSpaceContext *c, const float *tangent, float sign, int f, int i)
{
    float *to = job(c)->out + 4 * (3 * f + i);
    memcpy(to, tangent, 12);
    to[3] = -sign; // V grows downwards in glTF
}

API void g3dn_tangents(const float *corners, size_t count, float *out, size_t)
{
    SMikkTSpaceInterface calls = {};
    calls.m_getNumFaces = job_faces;
    calls.m_getNumVerticesOfFace = job_sides;
    calls.m_getPosition = job_position;
    calls.m_getNormal = job_normal;
    calls.m_getTexCoord = job_uv;
    calls.m_setTSpaceBasic = job_store;
    tangent_job own = { corners, count, out };
    SMikkTSpaceContext context = { &calls, &own };
    genTangSpaceDefault(&context);
}
