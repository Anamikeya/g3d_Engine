/* Starting shapes. */
#include "mesh.h"

#include <stdlib.h>

/* A ring is a loop of vertices, or a single vertex where it has no radius. */
typedef struct { int first, count; } ring;

static ring add_ring(g3d_mesh *mesh, g3d_vec3 center, g3d_vec3 u, g3d_vec3 v, float radius, int segments)
{
    ring r = { mesh->vert_count, radius > 1e-7f ? segments : 1 };
    if (r.count == 1) {
        g3d_mesh_vertex(mesh, center);
        return r;
    }
    for (int i = 0; i < segments; i++) {
        float a = 2 * G3D_PI * (float)i / (float)segments;
        g3d_vec3 offset = g3d_add(g3d_mul(u, cosf(a) * radius), g3d_mul(v, sinf(a) * radius));
        g3d_mesh_vertex(mesh, g3d_add(center, offset));
    }
    return r;
}

static void bridge(g3d_mesh *mesh, ring a, ring b)
{
    int segments = a.count > b.count ? a.count : b.count;
    if (segments == 1)
        return;
    for (int i = 0; i < segments; i++) {
        int j = (i + 1) % segments;
        int quad[4] = { a.first + i % a.count, b.first + i % b.count, b.first + j % b.count, a.first + j % a.count };
        g3d_mesh_face(mesh, quad, 4, NULL);
    }
}

static void cap(g3d_mesh *mesh, ring r, bool reverse)
{
    if (r.count < 3)
        return;
    int *loop = g3d_alloc((size_t)r.count, sizeof *loop);
    for (int i = 0; i < r.count; i++)
        loop[i] = r.first + (reverse ? r.count - 1 - i : i);
    g3d_mesh_face(mesh, loop, r.count, NULL);
    free(loop);
}

static void face_outwards(g3d_mesh *mesh)
{
    if (g3d_mesh_volume(mesh) < 0)
        g3d_mesh_flip(mesh);
}

void g3d_shape_box(g3d_mesh *mesh, g3d_vec3 size)
{
    static const int faces[6][4] = { { 4, 5, 7, 6 }, { 1, 0, 2, 3 }, { 5, 1, 3, 7 },
                                     { 0, 4, 6, 2 }, { 6, 7, 3, 2 }, { 0, 1, 5, 4 } };
    for (int i = 0; i < 8; i++)
        g3d_mesh_vertex(mesh, g3d_v3(i & 1 ? size.x / 2 : -size.x / 2, i & 2 ? size.y / 2 : -size.y / 2,
                                     i & 4 ? size.z / 2 : -size.z / 2));
    for (int i = 0; i < 6; i++)
        g3d_mesh_face(mesh, faces[i], 4, NULL);
}

void g3d_shape_plane(g3d_mesh *mesh, float width, float depth)
{
    static const int quad[4] = { 0, 1, 2, 3 };
    g3d_mesh_vertex(mesh, g3d_v3(-width / 2, 0, depth / 2));
    g3d_mesh_vertex(mesh, g3d_v3(width / 2, 0, depth / 2));
    g3d_mesh_vertex(mesh, g3d_v3(width / 2, 0, -depth / 2));
    g3d_mesh_vertex(mesh, g3d_v3(-width / 2, 0, -depth / 2));
    g3d_mesh_face(mesh, quad, 4, NULL);
}

void g3d_shape_icosphere(g3d_mesh *mesh, float radius, int subdivisions)
{
    static const int faces[20][3] = {
        { 0, 11, 5 }, { 0, 5, 1 },  { 0, 1, 7 },   { 0, 7, 10 }, { 0, 10, 11 }, { 1, 5, 9 }, { 5, 11, 4 },
        { 11, 10, 2 }, { 10, 7, 6 }, { 7, 1, 8 },   { 3, 9, 4 },  { 3, 4, 2 },   { 3, 2, 6 }, { 3, 6, 8 },
        { 3, 8, 9 },   { 4, 9, 5 },  { 2, 4, 11 },  { 6, 2, 10 }, { 8, 6, 7 },   { 9, 8, 1 },
    };
    const float t = 1.6180339887f;
    const g3d_vec3 points[12] = { { -1, t, 0 }, { 1, t, 0 }, { -1, -t, 0 }, { 1, -t, 0 }, { 0, -1, t }, { 0, 1, t },
                                  { 0, -1, -t }, { 0, 1, -t }, { t, 0, -1 }, { t, 0, 1 }, { -t, 0, -1 }, { -t, 0, 1 } };
    for (int i = 0; i < 12; i++)
        g3d_mesh_vertex(mesh, points[i]);
    for (int i = 0; i < 20; i++)
        g3d_mesh_face(mesh, faces[i], 3, NULL);
    for (int level = 0; level < subdivisions; level++) {
        g3d_mesh finer = g3d_mesh_new();
        g3d_edges edges = g3d_edges_new(mesh);
        for (int v = 0; v < mesh->vert_count; v++)
            g3d_mesh_vertex(&finer, mesh->verts[v]);
        int *middle = g3d_alloc((size_t)mesh->corner_count, sizeof *middle);
        for (int c = 0; c < mesh->corner_count; c++) {
            int a = mesh->corners[c].vertex, b = mesh->corners[g3d_corner_next(mesh, &edges, c)].vertex;
            int twin = g3d_edges_find(&edges, mesh, b, a);
            middle[c] = twin < c ? middle[twin] : g3d_mesh_vertex(&finer, g3d_lerp(mesh->verts[a], mesh->verts[b], 0.5f));
        }
        for (int f = 0; f < mesh->face_count; f++) {
            int c = mesh->faces[f].first;
            for (int i = 0; i < 3; i++) {
                int corner[3] = { mesh->corners[c + i].vertex, middle[c + i], middle[c + (i + 2) % 3] };
                g3d_mesh_face(&finer, corner, 3, NULL);
            }
            g3d_mesh_face(&finer, middle + c, 3, NULL);
        }
        free(middle);
        g3d_edges_free(&edges);
        g3d_mesh_free(mesh);
        *mesh = finer;
        for (int v = 0; v < mesh->vert_count; v++)
            mesh->verts[v] = g3d_normalize(mesh->verts[v]);
    }
    for (int v = 0; v < mesh->vert_count; v++)
        mesh->verts[v] = g3d_mul(g3d_normalize(mesh->verts[v]), radius);
}

void g3d_shape_torus(g3d_mesh *mesh, float radius, float thickness, int segments, int sides)
{
    ring first = { 0, 0 }, previous = { 0, 0 };
    for (int i = 0; i < segments; i++) {
        float a = 2 * G3D_PI * (float)i / (float)segments;
        g3d_vec3 out = g3d_v3(cosf(a), 0, sinf(a));
        ring r = add_ring(mesh, g3d_mul(out, radius), out, g3d_v3(0, 1, 0), thickness, sides);
        if (i)
            bridge(mesh, previous, r);
        else
            first = r;
        previous = r;
    }
    bridge(mesh, previous, first);
    face_outwards(mesh);
}

bool g3d_shape_lathe(g3d_mesh *mesh, const g3d_vec2 *profile, int count, int segments, bool loop)
{
    for (int i = 0; i < count; i++)
        if (profile[i].x < 0)
            return g3d_fail("profile point %d has a negative radius", i);
    ring first = { 0, 0 }, previous = { 0, 0 };
    for (int i = 0; i < count; i++) {
        ring r = add_ring(mesh, g3d_v3(0, profile[i].y, 0), g3d_v3(1, 0, 0), g3d_v3(0, 0, 1), profile[i].x, segments);
        if (i)
            bridge(mesh, previous, r);
        else
            first = r;
        previous = r;
    }
    if (loop) {
        bridge(mesh, previous, first);
    } else {
        cap(mesh, first, false);
        cap(mesh, previous, true);
    }
    if (!mesh->face_count)
        return g3d_fail("the profile has no surface: at least one point needs a radius above 0");
    face_outwards(mesh);
    return true;
}

bool g3d_shape_tube(g3d_mesh *mesh, const g3d_vec3 *path, const float *radii, int count, int sides)
{
    for (int i = 0; i + 1 < count; i++)
        if (g3d_length(g3d_sub(path[i + 1], path[i])) < 1e-6f)
            return g3d_fail("path points %d and %d are in the same place", i, i + 1);
    g3d_vec3 u = { 0, 0, 0 };
    ring first = { 0, 0 }, previous = { 0, 0 };
    for (int i = 0; i < count; i++) {
        g3d_vec3 in = g3d_normalize(g3d_sub(path[i ? i : 1], path[i ? i - 1 : 0]));
        g3d_vec3 out = i + 1 < count ? g3d_normalize(g3d_sub(path[i + 1], path[i])) : in;
        g3d_vec3 along = g3d_normalize(g3d_add(in, out));
        if (g3d_length(along) < 0.5f)
            return g3d_fail("the path turns straight back at point %d", i);
        if (!i) {
            g3d_vec3 helper = fabsf(along.y) < 0.9f ? g3d_v3(0, 1, 0) : g3d_v3(1, 0, 0);
            u = g3d_cross(helper, along);
        }
        /* Carry the previous ring's direction forward so the tube never twists. */
        u = g3d_normalize(g3d_sub(u, g3d_mul(along, g3d_dot(u, along))));
        if (g3d_length(u) < 0.5f)
            return g3d_fail("the path bends too sharply at point %d; add points around the bend", i);
        g3d_vec3 v = g3d_cross(u, along);
        ring r = add_ring(mesh, path[i], u, v, radii[i], sides);
        if (i)
            bridge(mesh, previous, r);
        else
            first = r;
        previous = r;
    }
    cap(mesh, first, false);
    cap(mesh, previous, true);
    if (!mesh->face_count)
        return g3d_fail("the tube has no surface: at least one radius must be above 0");
    face_outwards(mesh);
    return true;
}

static float side_of(g3d_vec2 a, g3d_vec2 b, g3d_vec2 p)
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

bool g3d_shape_prism(g3d_mesh *mesh, const g3d_vec2 *outline, int count, float depth)
{
    for (int i = 0; i < count; i++) {
        g3d_vec2 a = outline[i], b = outline[(i + 1) % count];
        if (hypotf(b.x - a.x, b.y - a.y) < 1e-6f)
            return g3d_fail("outline points %d and %d are in the same place; do not repeat the first point at the end",
                            i, (i + 1) % count);
        for (int j = i + 2; j < count; j++) {
            if ((j + 1) % count == i)
                continue;
            g3d_vec2 c = outline[j], d = outline[(j + 1) % count];
            if (side_of(a, b, c) * side_of(a, b, d) < 0 && side_of(c, d, a) * side_of(c, d, b) < 0)
                return g3d_fail("the outline crosses itself between points %d and %d", i, j);
        }
    }
    ring back = { mesh->vert_count, count }, front = { mesh->vert_count + count, count };
    for (int side = 0; side < 2; side++)
        for (int i = 0; i < count; i++)
            g3d_mesh_vertex(mesh, g3d_v3(outline[i].x, outline[i].y, side ? depth / 2 : -depth / 2));
    bridge(mesh, back, front);
    cap(mesh, back, false);
    cap(mesh, front, true);
    face_outwards(mesh);
    return true;
}
