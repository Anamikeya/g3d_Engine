/* Modelling edits. */
#include "mesh.h"

#include <stdlib.h>
#include <string.h>

/* Replaces a mesh's geometry and keeps its settings. */
static void replace(g3d_mesh *mesh, g3d_mesh *result)
{
    result->smooth_angle = mesh->smooth_angle;
    result->uv_method = mesh->uv_method;
    result->uv_scale = mesh->uv_scale;
    result->uv_axis = mesh->uv_axis;
    g3d_mesh_free(mesh);
    *mesh = *result;
    g3d_mesh_remove_unused(mesh);
}

/* Imported UVs cannot be recomputed for new faces, so they give way to the
   automatic method. */
static void topology_changed(g3d_mesh *mesh)
{
    mesh->uv_valid = false;
    if (mesh->uv_method == G3D_UV_IMPORTED)
        mesh->uv_method = G3D_UV_SMART;
}

static g3d_vec3 vert(const g3d_mesh *mesh, int corner) { return mesh->verts[mesh->corners[corner].vertex]; }

int g3d_extrude(g3d_mesh *mesh, float distance, const g3d_vec3 *direction, float scale)
{
    g3d_edges edges = g3d_edges_new(mesh);
    int old_faces = mesh->face_count, old_verts = mesh->vert_count, selected = 0;
    int *moved = g3d_alloc((size_t)old_verts, sizeof *moved);
    int *planes = g3d_alloc((size_t)old_verts, sizeof *planes);
    g3d_vec3 *normals = g3d_alloc((size_t)old_verts, sizeof *normals);
    g3d_bounds bounds = g3d_bounds_empty();
    for (int f = 0; f < old_faces; f++) {
        if (!mesh->faces[f].selected)
            continue;
        selected++;
        g3d_vec3 normal = g3d_face_normal(mesh, f);
        for (int i = 0; i < mesh->faces[f].count; i++) {
            int v = mesh->corners[mesh->faces[f].first + i].vertex;
            /* Faces lying in one plane must count once, or their number
               would tilt the direction. */
            if (g3d_dot(normals[v], normal) < 0.999f) {
                normals[v] = g3d_add(normals[v], normal);
                planes[v]++;
            }
            moved[v] = 1;
            g3d_bounds_add(&bounds, mesh->verts[v]);
        }
    }
    g3d_vec3 center = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f);
    for (int v = 0; v < old_verts; v++) {
        if (!moved[v])
            continue;
        /* Longer at corners, so that walls keep an even thickness. */
        float length2 = g3d_dot(normals[v], normals[v]);
        g3d_vec3 n = direction ? g3d_normalize(*direction)
                               : g3d_mul(normals[v], (float)planes[v] / fmaxf(length2, 0.3f * (float)planes[v]));
        g3d_vec3 p = g3d_add(center, g3d_mul(g3d_sub(mesh->verts[v], center), scale));
        moved[v] = g3d_mesh_vertex(mesh, g3d_add(p, g3d_mul(n, distance)));
    }
    for (int f = 0; f < old_faces; f++) {
        if (!mesh->faces[f].selected)
            continue;
        g3d_face old = mesh->faces[f];
        int first = old.first, count = old.count;
        for (int i = 0; i < count; i++) {
            int a = mesh->corners[first + i].vertex, b = mesh->corners[first + (i + 1) % count].vertex;
            int twin = g3d_edges_find(&edges, mesh, b, a);
            if (twin >= 0 && mesh->faces[edges.corner_face[twin]].selected)
                continue;
            int wall[4] = { a, b, moved[b], moved[a] };
            g3d_mesh_face(mesh, wall, 4, &old);
        }
    }
    for (int f = 0; f < old_faces; f++)
        for (int i = 0; mesh->faces[f].selected && i < mesh->faces[f].count; i++) {
            g3d_corner *corner = &mesh->corners[mesh->faces[f].first + i];
            corner->vertex = moved[corner->vertex];
        }
    free(normals);
    free(planes);
    free(moved);
    g3d_edges_free(&edges);
    g3d_mesh_remove_unused(mesh);
    topology_changed(mesh);
    return selected;
}

/* The point `amount` inside the corner between the edges from a to p and from
   p to b. */
static g3d_vec3 inner_corner(g3d_vec3 a, g3d_vec3 p, g3d_vec3 b, g3d_vec3 normal, float amount)
{
    g3d_vec3 n1 = g3d_normalize(g3d_cross(normal, g3d_sub(p, a)));
    g3d_vec3 n2 = g3d_normalize(g3d_cross(normal, g3d_sub(b, p)));
    float k = fmaxf(1.0f + g3d_dot(n1, n2), 0.05f);
    return g3d_add(p, g3d_mul(g3d_add(n1, n2), amount / k));
}

bool g3d_inset(g3d_mesh *mesh, float amount, float depth)
{
    int old_faces = mesh->face_count;
    for (int f = 0; f < old_faces; f++) {
        if (!mesh->faces[f].selected)
            continue;
        g3d_face old = mesh->faces[f];
        int first = old.first, count = old.count;
        g3d_vec3 normal = g3d_face_normal(mesh, f);
        int base = mesh->vert_count;
        for (int i = 0; i < count; i++)
            g3d_mesh_vertex(mesh, inner_corner(vert(mesh, first + (i + count - 1) % count), vert(mesh, first + i),
                                               vert(mesh, first + (i + 1) % count), normal, amount));
        for (int i = 0; i < count; i++) {
            int j = (i + 1) % count;
            g3d_vec3 before = g3d_sub(vert(mesh, first + j), vert(mesh, first + i));
            if (g3d_dot(before, g3d_sub(mesh->verts[base + j], mesh->verts[base + i])) <= 0)
                return g3d_fail("an inset of %g is too large for face %d (its edge is %g long); use a smaller amount, or leave out "
                                "narrow faces made by 'bevel' with 'select' {\"direction\": \"top\", \"angle\": 10}",
                                amount, f, g3d_length(before));
        }
        for (int i = 0; i < count; i++) {
            int j = (i + 1) % count;
            int border[4] = { mesh->corners[first + i].vertex, mesh->corners[first + j].vertex, base + j, base + i };
            g3d_mesh_face(mesh, border, 4, &old);
        }
        for (int i = 0; i < count; i++) {
            mesh->corners[first + i].vertex = base + i;
            mesh->verts[base + i] = g3d_add(mesh->verts[base + i], g3d_mul(normal, depth));
        }
    }
    topology_changed(mesh);
    return true;
}

/* Where a corner goes when only one of its two edges is cut: along the other. */
static g3d_vec3 slide(g3d_vec3 p, g3d_vec3 kept, g3d_vec3 cut, float amount)
{
    g3d_vec3 along = g3d_normalize(g3d_sub(kept, p));
    float sine = g3d_length(g3d_cross(along, g3d_normalize(g3d_sub(cut, p))));
    return g3d_mul(along, amount / fmaxf(sine, 0.2f));
}

typedef struct {
    int *point;       /* per corner: the new vertex */
    int *polygon;     /* the new vertices around each old vertex, end to end */
    int *polygon_end; /* where each of those lists ends */
    int polygons;
} bevel_plan;

static void plan_bevel(const g3d_mesh *mesh, const g3d_edges *edges, const bool *sharp, float amount,
                       g3d_mesh *result, bevel_plan *plan)
{
    bool *done = g3d_alloc((size_t)mesh->corner_count, sizeof *done);
    int used = 0;
    result->vert_count = 0;
    plan->polygons = 0;
    for (int seed = 0; seed < mesh->corner_count; seed++) {
        if (done[seed])
            continue;
        /* Walk around the vertex, starting after a cut edge if there is one. */
        int start = seed, c = seed;
        do {
            if (sharp[c]) {
                start = c;
                break;
            }
            c = g3d_edges_find(edges, mesh, mesh->corners[c].vertex,
                               mesh->corners[g3d_corner_previous(mesh, edges, c)].vertex);
        } while (c != seed);
        int cuts = 0;
        c = start;
        do {
            cuts += sharp[c];
            c = g3d_edges_find(edges, mesh, mesh->corners[c].vertex,
                               mesh->corners[g3d_corner_previous(mesh, edges, c)].vertex);
        } while (c != start);

        g3d_vec3 p = vert(mesh, start), offset = { 0, 0, 0 };
        int samples = 0, polygon_start = used;
        c = start;
        do {
            int next = g3d_corner_next(mesh, edges, c), previous = g3d_corner_previous(mesh, edges, c);
            bool cut_out = sharp[c], cut_in = sharp[previous];
            g3d_vec3 normal = g3d_face_normal(mesh, edges->corner_face[c]);
            if (cut_out && cut_in)
                offset = g3d_sub(inner_corner(vert(mesh, previous), p, vert(mesh, next), normal, amount), p), samples = 1;
            else if (cut_out)
                offset = g3d_add(offset, slide(p, vert(mesh, previous), vert(mesh, next), amount)), samples++;
            else if (cut_in)
                offset = g3d_add(offset, slide(p, vert(mesh, next), vert(mesh, previous), amount)), samples++;
            done[c] = true;
            plan->point[c] = result->vert_count;
            int twin = g3d_edges_find(edges, mesh, mesh->corners[c].vertex, mesh->corners[previous].vertex);
            if (cut_in || twin == start) {
                /* A single cut fades out here, so the vertex stays put. */
                if (samples && cuts > 1)
                    offset = g3d_mul(offset, 1.0f / (float)samples);
                else
                    offset = g3d_v3(0, 0, 0);
                plan->polygon[used++] = g3d_mesh_vertex(result, g3d_add(p, offset));
                offset = g3d_v3(0, 0, 0);
                samples = 0;
            }
            c = twin;
        } while (c != start);
        if (used - polygon_start >= 3)
            plan->polygon_end[plan->polygons++] = used;
        else
            used = polygon_start;
    }
    free(done);
}

static bool bevel_fits(const g3d_mesh *mesh, const g3d_edges *edges, const int *point, const g3d_mesh *result)
{
    for (int c = 0; c < mesh->corner_count; c++) {
        int next = g3d_corner_next(mesh, edges, c);
        g3d_vec3 before = g3d_sub(vert(mesh, next), vert(mesh, c));
        g3d_vec3 after = g3d_sub(result->verts[point[next]], result->verts[point[c]]);
        if (g3d_dot(before, after) < 0.02f * g3d_dot(before, before))
            return false;
    }
    return true;
}

bool g3d_bevel(g3d_mesh *mesh, float *amount, float angle)
{
    g3d_edges edges = g3d_edges_new(mesh);
    bool *sharp = g3d_alloc((size_t)mesh->corner_count, sizeof *sharp);
    float limit = cosf(g3d_radians(angle));
    int cut = 0;
    bool closed = !edges.duplicates;
    for (int c = 0; closed && c < mesh->corner_count; c++) {
        int next = g3d_corner_next(mesh, &edges, c);
        int twin = g3d_edges_find(&edges, mesh, mesh->corners[next].vertex, mesh->corners[c].vertex);
        if (twin < 0) {
            closed = false;
            break;
        }
        int f = edges.corner_face[c], g = edges.corner_face[twin];
        sharp[c] = (mesh->faces[f].selected || mesh->faces[g].selected) &&
                   g3d_dot(g3d_face_normal(mesh, f), g3d_face_normal(mesh, g)) < limit;
        cut += sharp[c];
    }
    if (!closed || !cut) {
        free(sharp);
        g3d_edges_free(&edges);
        return closed ? g3d_fail("no selected edge is sharper than %g degrees; use a smaller angle", angle)
                      : g3d_fail("bevel needs a closed mesh, and this one has open or badly joined edges");
    }

    size_t corners = (size_t)mesh->corner_count;
    bevel_plan plan = { g3d_alloc(corners, sizeof(int)), g3d_alloc(corners, sizeof(int)),
                        g3d_alloc(corners, sizeof(int)), 0 };
    g3d_mesh result = g3d_mesh_new();
    int tries = 0;
    for (; tries < 40; tries++) {
        plan_bevel(mesh, &edges, sharp, *amount, &result, &plan);
        if (bevel_fits(mesh, &edges, plan.point, &result))
            break;
        *amount *= 0.8f;
    }
    if (tries < 40) {
        int *loop = g3d_alloc(corners, sizeof *loop);
        for (int f = 0; f < mesh->face_count; f++) {
            for (int i = 0; i < mesh->faces[f].count; i++)
                loop[i] = plan.point[mesh->faces[f].first + i];
            g3d_mesh_face(&result, loop, mesh->faces[f].count, &mesh->faces[f]);
        }
        for (int c = 0; c < mesh->corner_count; c++) {
            int next = g3d_corner_next(mesh, &edges, c);
            int twin = g3d_edges_find(&edges, mesh, mesh->corners[next].vertex, mesh->corners[c].vertex);
            if (!sharp[c] || twin < c)
                continue;
            int strip[4] = { plan.point[next], plan.point[c], plan.point[g3d_corner_next(mesh, &edges, twin)],
                             plan.point[twin] };
            int face = g3d_mesh_face(&result, strip, 4, &mesh->faces[edges.corner_face[c]]);
            if (face >= 0)
                result.faces[face].selected = true;
        }
        int *face_at = g3d_alloc((size_t)result.vert_count, sizeof *face_at);
        for (int c = 0; c < mesh->corner_count; c++)
            face_at[plan.point[c]] = edges.corner_face[c];
        int start = 0;
        for (int i = 0; i < plan.polygons; i++) {
            const g3d_face *like = &mesh->faces[face_at[plan.polygon[start]]];
            int face = g3d_mesh_face(&result, plan.polygon + start, plan.polygon_end[i] - start, like);
            if (face >= 0)
                result.faces[face].selected = true;
            start = plan.polygon_end[i];
        }
        free(face_at);
        free(loop);
        replace(mesh, &result);
        topology_changed(mesh);
    }
    free(plan.point);
    free(plan.polygon);
    free(plan.polygon_end);
    free(sharp);
    g3d_edges_free(&edges);
    if (tries < 40)
        return true;
    g3d_mesh_free(&result);
    return g3d_fail("no bevel fits these edges; the mesh may have folded or zero-area faces");
}

bool g3d_subdivide(g3d_mesh *mesh, bool smooth)
{
    if (mesh->corner_count > G3D_MAX_FACES)
        return g3d_fail("subdividing would create %d faces; the limit is %d", mesh->corner_count, G3D_MAX_FACES);
    g3d_edges edges = g3d_edges_new(mesh);
    if (edges.duplicates) {
        g3d_edges_free(&edges);
        return g3d_fail("subdivide needs a mesh without badly joined edges; run inspect to see them");
    }
    int verts = mesh->vert_count, corners = mesh->corner_count;
    g3d_mesh result = g3d_mesh_new();
    g3d_vec3 *centers = g3d_alloc((size_t)mesh->face_count, sizeof *centers);
    g3d_vec3 *face_sum = g3d_alloc((size_t)verts, sizeof *face_sum), *edge_sum = g3d_alloc((size_t)verts, sizeof *edge_sum);
    g3d_vec3 *border_sum = g3d_alloc((size_t)verts, sizeof *border_sum);
    int *faces_at = g3d_alloc((size_t)verts, sizeof *faces_at), *edges_at = g3d_alloc((size_t)verts, sizeof *edges_at);
    int *borders_at = g3d_alloc((size_t)verts, sizeof *borders_at), *middle = g3d_alloc((size_t)corners, sizeof *middle);

    for (int f = 0; f < mesh->face_count; f++)
        centers[f] = g3d_face_center(mesh, f);
    for (int v = 0; v < verts; v++)
        g3d_mesh_vertex(&result, mesh->verts[v]);
    for (int c = 0; c < corners; c++) {
        int a = mesh->corners[c].vertex, b = mesh->corners[g3d_corner_next(mesh, &edges, c)].vertex;
        int twin = g3d_edges_find(&edges, mesh, b, a);
        g3d_vec3 half = g3d_lerp(mesh->verts[a], mesh->verts[b], 0.5f), center = centers[edges.corner_face[c]];
        face_sum[a] = g3d_add(face_sum[a], center);
        faces_at[a]++;
        if (twin >= 0 && twin < c) {
            middle[c] = middle[twin];
            continue;
        }
        g3d_vec3 point = half;
        if (twin >= 0 && smooth)
            point = g3d_lerp(half, g3d_lerp(center, centers[edges.corner_face[twin]], 0.5f), 0.5f);
        middle[c] = g3d_mesh_vertex(&result, point);
        for (int end = 0; end < 2; end++) {
            int v = end ? b : a;
            edge_sum[v] = g3d_add(edge_sum[v], half);
            edges_at[v]++;
            if (twin < 0) {
                border_sum[v] = g3d_add(border_sum[v], half);
                borders_at[v]++;
            }
        }
    }
    for (int v = 0; smooth && v < verts; v++) {
        g3d_vec3 p = mesh->verts[v];
        if (borders_at[v]) {
            g3d_vec3 average = g3d_mul(border_sum[v], 1.0f / (float)borders_at[v]);
            result.verts[v] = g3d_lerp(p, average, 0.5f);
        } else if (faces_at[v]) {
            float n = (float)faces_at[v];
            g3d_vec3 f = g3d_mul(face_sum[v], 1 / n), e = g3d_mul(edge_sum[v], 1.0f / (float)edges_at[v]);
            result.verts[v] = g3d_mul(g3d_add(g3d_add(f, g3d_mul(e, 2)), g3d_mul(p, n - 3)), 1 / n);
        }
    }
    for (int f = 0; f < mesh->face_count; f++) {
        const g3d_face *face = &mesh->faces[f];
        int center = g3d_mesh_vertex(&result, centers[f]);
        for (int i = 0; i < face->count; i++) {
            int c = face->first + i, before = face->first + (i + face->count - 1) % face->count;
            int quad[4] = { mesh->corners[c].vertex, middle[c], center, middle[before] };
            int added = g3d_mesh_face(&result, quad, 4, face);
            if (added >= 0)
                result.faces[added].selected = face->selected;
        }
    }
    free(centers);
    free(face_sum);
    free(edge_sum);
    free(border_sum);
    free(faces_at);
    free(edges_at);
    free(borders_at);
    free(middle);
    g3d_edges_free(&edges);
    replace(mesh, &result);
    topology_changed(mesh);
    return true;
}

void g3d_delete_selected(g3d_mesh *mesh)
{
    int kept = 0;
    for (int f = 0; f < mesh->face_count; f++)
        if (!mesh->faces[f].selected)
            mesh->faces[kept++] = mesh->faces[f];
    mesh->face_count = kept;
    g3d_mesh_remove_unused(mesh);
}

void g3d_mirror(g3d_mesh *mesh, int axis, float offset)
{
    g3d_bounds bounds = g3d_mesh_bounds(mesh);
    float tolerance = 1e-4f * g3d_length(g3d_sub(bounds.max, bounds.min));
    int old_verts = mesh->vert_count, old_faces;
    int *twin = g3d_alloc((size_t)old_verts, sizeof *twin);
    for (int v = 0; v < old_verts; v++) {
        float *value = axis == 0 ? &mesh->verts[v].x : axis == 1 ? &mesh->verts[v].y : &mesh->verts[v].z;
        if (fabsf(*value - offset) <= tolerance)
            *value = offset;
    }
    /* A face lying on the mirror plane would end up inside the joined shape. */
    for (int f = 0; f < mesh->face_count; f++) {
        g3d_face *face = &mesh->faces[f];
        face->selected = true;
        for (int i = 0; i < face->count; i++)
            face->selected = face->selected && g3d_axis(vert(mesh, face->first + i), axis) == offset;
    }
    old_faces = 0;
    for (int f = 0; f < mesh->face_count; f++)
        if (!mesh->faces[f].selected)
            mesh->faces[old_faces++] = mesh->faces[f];
    mesh->face_count = old_faces;
    for (int v = 0; v < old_verts; v++) {
        g3d_vec3 p = mesh->verts[v];
        if (g3d_axis(p, axis) == offset) {
            twin[v] = v;
            continue;
        }
        if (axis == 0)
            p.x = 2 * offset - p.x;
        else if (axis == 1)
            p.y = 2 * offset - p.y;
        else
            p.z = 2 * offset - p.z;
        twin[v] = g3d_mesh_vertex(mesh, p);
    }
    for (int f = 0; f < old_faces; f++) {
        g3d_face face = mesh->faces[f];
        int *loop = g3d_alloc((size_t)face.count, sizeof *loop);
        for (int i = 0; i < face.count; i++)
            loop[i] = twin[mesh->corners[face.first + face.count - 1 - i].vertex];
        int added = g3d_mesh_face(mesh, loop, face.count, &face);
        if (added >= 0) {
            mesh->faces[added].selected = true;
            for (int i = 0; i < face.count; i++)
                mesh->corners[mesh->faces[added].first + i].uv = mesh->corners[face.first + face.count - 1 - i].uv;
        }
        free(loop);
    }
    free(twin);
    g3d_mesh_remove_unused(mesh);
    /* Imported UVs are shared by both halves; others are worked out again. */
    if (mesh->uv_method != G3D_UV_IMPORTED)
        mesh->uv_valid = false;
}

static float along(const g3d_bounds *bounds, g3d_vec3 p, int axis)
{
    float low = g3d_axis(bounds->min, axis), size = g3d_axis(bounds->max, axis) - low;
    return size > 1e-9f ? (g3d_axis(p, axis) - low) / size : 0;
}

void g3d_taper(g3d_mesh *mesh, int axis, float factor)
{
    g3d_bounds bounds = g3d_mesh_bounds(mesh);
    g3d_vec3 center = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f);
    for (int v = 0; v < mesh->vert_count; v++) {
        g3d_vec3 *p = &mesh->verts[v];
        float s = 1 + (factor - 1) * along(&bounds, *p, axis);
        if (axis != 0)
            p->x = center.x + (p->x - center.x) * s;
        if (axis != 1)
            p->y = center.y + (p->y - center.y) * s;
        if (axis != 2)
            p->z = center.z + (p->z - center.z) * s;
    }
    if (mesh->uv_method != G3D_UV_IMPORTED)
        mesh->uv_valid = false;
}

void g3d_twist(g3d_mesh *mesh, int axis, float degrees)
{
    g3d_bounds bounds = g3d_mesh_bounds(mesh);
    g3d_vec3 center = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f);
    for (int v = 0; v < mesh->vert_count; v++) {
        float a = degrees * along(&bounds, mesh->verts[v], axis);
        g3d_vec3 turn = g3d_v3(axis == 0 ? a : 0, axis == 1 ? a : 0, axis == 2 ? a : 0);
        mesh->verts[v] = g3d_add(center, g3d_rotate(g3d_sub(mesh->verts[v], center), turn));
    }
    if (mesh->uv_method != G3D_UV_IMPORTED)
        mesh->uv_valid = false;
}

void g3d_roughen(g3d_mesh *mesh, float amount, float size, int seed)
{
    g3d_vec3 *normals = g3d_alloc((size_t)mesh->vert_count, sizeof *normals);
    for (int f = 0; f < mesh->face_count; f++) {
        g3d_vec3 normal = g3d_face_area_normal(mesh, f);
        for (int i = 0; i < mesh->faces[f].count; i++) {
            int v = mesh->corners[mesh->faces[f].first + i].vertex;
            normals[v] = g3d_add(normals[v], normal);
        }
    }
    for (int v = 0; v < mesh->vert_count; v++) {
        g3d_vec3 p = g3d_mul(mesh->verts[v], 1 / size);
        float n = 0.7f * g3d_noise(p, seed) + 0.3f * g3d_noise(g3d_mul(p, 2.3f), seed + 1);
        mesh->verts[v] = g3d_add(mesh->verts[v], g3d_mul(g3d_normalize(normals[v]), n * amount));
    }
    free(normals);
    if (mesh->uv_method != G3D_UV_IMPORTED)
        mesh->uv_valid = false;
}
