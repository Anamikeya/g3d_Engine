/* UV unwrapping. V grows downwards, as in glTF, so textures appear upright. */
#include "mesh.h"

#include <float.h>
#include <stdlib.h>

/* Projects along the side (0-5: +X -X +Y -Y +Z -Z) that a direction faces. */
static int side_of_direction(g3d_vec3 n)
{
    float x = fabsf(n.x), y = fabsf(n.y), z = fabsf(n.z);
    /* The margin stops faces at exactly 45 degrees from choosing at random. */
    if (y >= x * 0.999f && y >= z * 0.999f)
        return n.y >= 0 ? 2 : 3;
    if (x >= z * 0.999f)
        return n.x >= 0 ? 0 : 1;
    return n.z >= 0 ? 4 : 5;
}

static g3d_vec2 project(g3d_vec3 p, int side)
{
    switch (side) {
    case 0: return g3d_v2(-p.z, -p.y);
    case 1: return g3d_v2(p.z, -p.y);
    case 2: return g3d_v2(p.x, p.z);
    case 3: return g3d_v2(p.x, -p.z);
    case 4: return g3d_v2(p.x, -p.y);
    default: return g3d_v2(-p.x, -p.y);
    }
}

typedef struct { int id; g3d_vec2 min, max, at; } chart;

static int taller_first(const void *a, const void *b)
{
    const chart *x = a, *y = b;
    float hx = x->max.y - x->min.y, hy = y->max.y - y->min.y;
    return hx > hy ? -1 : hx < hy ? 1 : x->id - y->id;
}

/* Places charts in rows of the given width. Returns the height used. */
static float pack(chart *charts, int count, float width, float gap)
{
    float x = gap, y = gap, row = 0;
    for (int i = 0; i < count; i++) {
        float w = charts[i].max.x - charts[i].min.x, h = charts[i].max.y - charts[i].min.y;
        if (x > gap && x + w + gap > width) {
            x = gap;
            y += row + gap;
            row = 0;
        }
        charts[i].at = g3d_v2(x, y);
        x += w + gap;
        row = fmaxf(row, h);
    }
    return y + row + gap;
}

static void unwrap_smart(g3d_mesh *mesh)
{
    int faces = mesh->face_count, count = 0;
    float limit = fmaxf(0.5f, cosf(g3d_radians(mesh->smooth_angle)) - 1e-5f);
    g3d_edges edges = g3d_edges_new(mesh);
    int *side = g3d_alloc((size_t)faces, sizeof *side), *id = g3d_alloc((size_t)faces, sizeof *id);
    int *stack = g3d_alloc((size_t)faces, sizeof *stack);
    chart *charts = g3d_alloc((size_t)faces, sizeof *charts);
    for (int f = 0; f < faces; f++) {
        side[f] = side_of_direction(g3d_face_normal(mesh, f));
        id[f] = mesh->faces[f].strip >= 0 || mesh->faces[f].card ? -2 : -1;
    }
    float widest = 0, area = 0;
    for (int seed = 0; seed < faces; seed++) {
        if (id[seed] != -1)
            continue;
        chart *c = &charts[count];
        c->id = count;
        int depth = 0;
        stack[depth++] = seed;
        id[seed] = count;
        g3d_bounds bounds = g3d_bounds_empty();
        while (depth) {
            int f = stack[--depth];
            const g3d_face *face = &mesh->faces[f];
            for (int i = 0; i < face->count; i++) {
                g3d_corner *corner = &mesh->corners[face->first + i];
                corner->uv = project(mesh->verts[corner->vertex], side[seed]);
                g3d_bounds_add(&bounds, g3d_v3(corner->uv.x, corner->uv.y, 0));
                int to = mesh->corners[face->first + (i + 1) % face->count].vertex;
                int twin = g3d_edges_find(&edges, mesh, to, corner->vertex);
                if (twin < 0)
                    continue;
                /* Curved-in surfaces can overlap when projected, so only join
                   faces across edges that bend gently. Edges that look hard
                   are split too, or a baked pixel would sit on both sides. */
                int g = edges.corner_face[twin];
                if (id[g] == -1 && side[g] == side[seed] &&
                    g3d_dot(g3d_face_normal(mesh, f), g3d_face_normal(mesh, g)) > limit) {
                    id[g] = count;
                    stack[depth++] = g;
                }
            }
        }
        c->min = g3d_v2(bounds.min.x, bounds.min.y);
        c->max = g3d_v2(bounds.max.x, bounds.max.y);
        widest = fmaxf(widest, c->max.x - c->min.x);
        area += (c->max.x - c->min.x) * (c->max.y - c->min.y);
        count++;
    }
    qsort(charts, (size_t)count, sizeof *charts, taller_first);
    /* Try several widths and keep the layout that fills a square best. */
    float best = 0, size = 0, root = sqrtf(area);
    for (int i = 0; i < 24; i++) {
        float gap = 0.01f * root, width = fmaxf(widest + 2 * gap, root * (0.9f + 0.05f * (float)i));
        float used = fmaxf(width, pack(charts, count, width, gap));
        if (!i || used < size) {
            size = used;
            best = width;
        }
    }
    pack(charts, count, best, 0.01f * root);
    int *order = g3d_alloc((size_t)count, sizeof *order);
    for (int i = 0; i < count; i++)
        order[charts[i].id] = i;
    for (int f = 0; f < faces; f++) {
        if (id[f] < 0)
            continue;
        const chart *c = &charts[order[id[f]]];
        for (int i = 0; i < mesh->faces[f].count; i++) {
            g3d_vec2 *uv = &mesh->corners[mesh->faces[f].first + i].uv;
            uv->x = size > 0 ? (uv->x - c->min.x + c->at.x) / size : 0;
            uv->y = size > 0 ? (uv->y - c->min.y + c->at.y) / size : 0;
        }
    }
    free(order);
    free(charts);
    free(stack);
    free(id);
    free(side);
    g3d_edges_free(&edges);
}

static void unwrap_cylinder(g3d_mesh *mesh)
{
    g3d_bounds bounds = g3d_mesh_bounds(mesh);
    g3d_vec3 center = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f);
    float height = fmaxf(bounds.max.y - bounds.min.y, 1e-6f);
    float radius = fmaxf(fmaxf(bounds.max.x - bounds.min.x, bounds.max.z - bounds.min.z) / 2, 1e-6f);
    for (int f = 0; f < mesh->face_count; f++) {
        g3d_corner *corners = mesh->corners + mesh->faces[f].first;
        int count = mesh->faces[f].count;
        bool lid = fabsf(g3d_face_normal(mesh, f).y) > 0.8f;
        g3d_vec3 middle = g3d_sub(g3d_face_center(mesh, f), center);
        float middle_u = 0.5f - atan2f(middle.z, middle.x) / (2 * G3D_PI);
        for (int i = 0; i < count; i++) {
            g3d_vec3 p = g3d_sub(mesh->verts[corners[i].vertex], center);
            if (lid) {
                corners[i].uv = g3d_v2(0.5f + p.x / (2 * radius), 0.5f + p.z / (2 * radius));
                continue;
            }
            float u = middle_u;
            if (hypotf(p.x, p.z) > 1e-5f * radius)
                u = 0.5f - atan2f(p.z, p.x) / (2 * G3D_PI);
            /* Keep faces that cross the seam in one piece. */
            u -= roundf(u - middle_u);
            corners[i].uv = g3d_v2(u, (bounds.max.y - center.y - p.y) / height);
        }
    }
}

/* Whether two faces were cut from one flat face and still lie in its plane. */
static bool same_patch(const g3d_mesh *mesh, int f, int g)
{
    const g3d_face *a = &mesh->faces[f], *b = &mesh->faces[g];
    if (f == g)
        return true;
    if (!a->patch || a->patch != b->patch || a->strip != b->strip)
        return false;
    g3d_vec3 normal = g3d_face_normal(mesh, f), p = mesh->verts[mesh->corners[a->first].vertex];
    g3d_vec3 apart = g3d_sub(mesh->verts[mesh->corners[b->first].vertex], p);
    return g3d_dot(normal, g3d_face_normal(mesh, g)) > 0.9999f &&
           fabsf(g3d_dot(apart, normal)) <= 1e-3f * g3d_length(apart) + 1e-6f;
}

/* Fits the height of a face, or of all faces of its patch, into its strip, and
   keeps pixels square along U. */
static void fit_strip(g3d_mesh *mesh, int f, g3d_vec3 along, const g3d_strip *strip)
{
    g3d_corner *corners = mesh->corners + mesh->faces[f].first;
    int count = mesh->faces[f].count;
    g3d_vec3 across = g3d_cross(g3d_face_normal(mesh, f), along);
    float low = FLT_MAX, high = -FLT_MAX, height = strip->bottom - strip->top;
    bool cut = mesh->faces[f].patch != 0;
    for (int g = cut ? 0 : f; g < (cut ? mesh->face_count : f + 1); g++)
        for (int i = 0; i < mesh->faces[g].count && same_patch(mesh, f, g); i++) {
            float a = g3d_dot(mesh->verts[mesh->corners[mesh->faces[g].first + i].vertex], across);
            low = fminf(low, a);
            high = fmaxf(high, a);
        }
    float scale = height / fmaxf(high - low, 1e-6f), spare = 0;
    if (scale > strip->density) {
        /* Too small to need the whole strip: show its middle at normal size. */
        scale = strip->density;
        spare = (height - (high - low) * scale) / 2;
    }
    for (int i = 0; i < count; i++) {
        g3d_vec3 p = mesh->verts[corners[i].vertex];
        corners[i].uv = g3d_v2(g3d_dot(p, along) * scale, strip->top + spare + (high - g3d_dot(p, across)) * scale);
    }
}

static g3d_vec3 strip_direction(const g3d_mesh *mesh, const g3d_edges *edges, int f)
{
    const g3d_face *face = &mesh->faces[f];
    g3d_vec3 normal = g3d_face_normal(mesh, f), best = { 0, 0, 0 };
    best = g3d_sub(face->along, g3d_mul(normal, g3d_dot(face->along, normal)));
    if (g3d_length(best) < 0.1f) {
        best = g3d_v3(0, 0, 0);
        for (int g = face->patch ? 0 : f; g < (face->patch ? mesh->face_count : f + 1); g++)
            for (int i = 0; i < mesh->faces[g].count && same_patch(mesh, f, g); i++) {
                int a = mesh->corners[mesh->faces[g].first + i].vertex;
                int b = mesh->corners[mesh->faces[g].first + (i + 1) % mesh->faces[g].count].vertex;
                g3d_vec3 edge = g3d_sub(mesh->verts[b], mesh->verts[a]);
                if (g3d_length(edge) <= g3d_length(best) * 1.001f)
                    continue;
                /* Lines inside a patch only divide it up. */
                int twin = face->patch ? g3d_edges_find(edges, mesh, b, a) : -1;
                if (twin < 0 || !same_patch(mesh, f, edges->corner_face[twin]))
                    best = edge;
            }
    }
    best = g3d_normalize(best);
    /* Keep the top of the strip at the top of the face. */
    return g3d_cross(normal, best).y < -1e-4f ? g3d_mul(best, -1) : best;
}

static void unwrap_strips(g3d_mesh *mesh, const g3d_strip *strips)
{
    bool *done = g3d_alloc((size_t)mesh->face_count, sizeof *done);
    int *stack = g3d_alloc((size_t)mesh->face_count, sizeof *stack);
    g3d_vec3 *along = g3d_alloc((size_t)mesh->face_count, sizeof *along);
    g3d_edges edges = g3d_edges_new(mesh);
    for (int seed = 0; seed < mesh->face_count; seed++) {
        if (done[seed] || mesh->faces[seed].strip < 0)
            continue;
        int depth = 0;
        done[seed] = true;
        along[seed] = strip_direction(mesh, &edges, seed);
        fit_strip(mesh, seed, along[seed], &strips[mesh->faces[seed].strip]);
        stack[depth++] = seed;
        for (int g = seed + 1; g < mesh->face_count && mesh->faces[seed].patch; g++)
            if (!done[g] && same_patch(mesh, seed, g)) {
                done[g] = true;
                along[g] = along[seed];
                fit_strip(mesh, g, along[g], &strips[mesh->faces[g].strip]);
                stack[depth++] = g;
            }
        while (depth) {
            /* Carry direction and position over to neighbours that continue
               the surface, so that the strip runs on without a break. */
            int f = stack[--depth];
            g3d_face face = mesh->faces[f];
            g3d_vec3 across = g3d_cross(g3d_face_normal(mesh, f), along[f]);
            for (int i = 0; i < face.count; i++) {
                int a = face.first + i, b = face.first + (i + 1) % face.count;
                int twin = g3d_edges_find(&edges, mesh, mesh->corners[b].vertex, mesh->corners[a].vertex);
                int g = twin >= 0 ? edges.corner_face[twin] : f;
                g3d_vec3 normal = g3d_face_normal(mesh, g);
                g3d_vec3 edge = g3d_normalize(
                    g3d_sub(mesh->verts[mesh->corners[b].vertex], mesh->verts[mesh->corners[a].vertex]));
                if (done[g] || mesh->faces[g].strip != face.strip || g3d_dot(normal, g3d_face_normal(mesh, f)) < 0.5f ||
                    fabsf(g3d_dot(edge, across)) < 0.7f)
                    continue;
                along[g] = g3d_normalize(g3d_sub(along[f], g3d_mul(normal, g3d_dot(along[f], normal))));
                /* A direction that was asked for wins over the neighbour's. */
                g3d_vec3 own = strip_direction(mesh, &edges, g);
                if (g3d_length(mesh->faces[g].along) > 0 && fabsf(g3d_dot(own, along[g])) < 0.9f)
                    continue;
                done[g] = true;
                fit_strip(mesh, g, along[g], &strips[face.strip]);
                float shift = mesh->corners[b].uv.x - mesh->corners[twin].uv.x;
                for (int k = 0; k < mesh->faces[g].count; k++)
                    mesh->corners[mesh->faces[g].first + k].uv.x += shift;
                stack[depth++] = g;
                for (int h = 0; h < mesh->face_count && mesh->faces[g].patch; h++)
                    if (!done[h] && same_patch(mesh, g, h)) {
                        done[h] = true;
                        along[h] = along[g];
                        fit_strip(mesh, h, along[h], &strips[face.strip]);
                        for (int k = 0; k < mesh->faces[h].count; k++)
                            mesh->corners[mesh->faces[h].first + k].uv.x += shift;
                        stack[depth++] = h;
                    }
            }
        }
    }
    g3d_edges_free(&edges);
    free(along);
    free(stack);
    free(done);
}

static void project_sides(g3d_mesh *mesh)
{
    bool planar = mesh->uv_method == G3D_UV_PLANAR;
    static const int axis_side[3] = { 0, 2, 4 };
    g3d_bounds bounds = g3d_bounds_empty();
    for (int f = 0; f < mesh->face_count; f++) {
        int side = planar ? axis_side[mesh->uv_axis] : side_of_direction(g3d_face_normal(mesh, f));
        for (int i = 0; i < mesh->faces[f].count; i++) {
            g3d_corner *corner = &mesh->corners[mesh->faces[f].first + i];
            corner->uv = project(mesh->verts[corner->vertex], side);
            g3d_bounds_add(&bounds, g3d_v3(corner->uv.x, corner->uv.y, 0));
        }
    }
    g3d_vec2 origin = g3d_v2(0, 0), scale = g3d_v2(1 / mesh->uv_scale, 1 / mesh->uv_scale);
    if (planar) {
        origin = g3d_v2(bounds.min.x, bounds.min.y);
        scale = g3d_v2(1 / fmaxf(bounds.max.x - bounds.min.x, 1e-6f), 1 / fmaxf(bounds.max.y - bounds.min.y, 1e-6f));
    }
    for (int c = 0; c < mesh->corner_count; c++) {
        g3d_vec2 *uv = &mesh->corners[c].uv;
        *uv = g3d_v2((uv->x - origin.x) * scale.x, (uv->y - origin.y) * scale.y);
    }
}

void g3d_mesh_update_uv(g3d_mesh *mesh, const g3d_strip *strips)
{
    if (mesh->uv_valid || !mesh->face_count)
        return;
    mesh->uv_valid = true;
    bool cards = g3d_mesh_has_cards(mesh);
    g3d_corner *fixed = cards ? g3d_copy(mesh->corners, (size_t)mesh->corner_count, sizeof *fixed) : NULL;
    switch (mesh->uv_method) {
    case G3D_UV_SMART: unwrap_smart(mesh); break;
    case G3D_UV_CYLINDER: unwrap_cylinder(mesh); break;
    case G3D_UV_BOX:
    case G3D_UV_PLANAR: project_sides(mesh); break;
    case G3D_UV_IMPORTED: break;
    }
    unwrap_strips(mesh, strips);
    for (int f = 0; cards && f < mesh->face_count; f++)
        for (int i = 0; i < mesh->faces[f].count && mesh->faces[f].card; i++)
            mesh->corners[mesh->faces[f].first + i].uv = fixed[mesh->faces[f].first + i].uv;
    free(fixed);
}
