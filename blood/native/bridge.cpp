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
