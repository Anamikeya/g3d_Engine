#include "mesh.h"

#include <stdlib.h>
#include <string.h>

g3d_mesh g3d_mesh_new(void)
{
    g3d_mesh mesh = { 0 };
    mesh.smooth_angle = 30.0f;
    mesh.uv_method = G3D_UV_SMART;
    mesh.uv_scale = 1.0f;
    mesh.uv_axis = 1;
    return mesh;
}

void g3d_mesh_free(g3d_mesh *mesh)
{
    free(mesh->verts);
    free(mesh->skin);
    free(mesh->corners);
    free(mesh->faces);
    *mesh = g3d_mesh_new();
}

g3d_mesh g3d_mesh_clone(const g3d_mesh *mesh)
{
    g3d_mesh copy = *mesh;
    copy.verts = g3d_copy(mesh->verts, (size_t)mesh->vert_count, sizeof *mesh->verts);
    copy.skin = mesh->skin ? g3d_copy(mesh->skin, (size_t)mesh->vert_count, sizeof *mesh->skin) : NULL;
    copy.skin_capacity = mesh->vert_count;
    copy.corners = g3d_copy(mesh->corners, (size_t)mesh->corner_count, sizeof *mesh->corners);
    copy.faces = g3d_copy(mesh->faces, (size_t)mesh->face_count, sizeof *mesh->faces);
    copy.vert_capacity = mesh->vert_count;
    copy.corner_capacity = mesh->corner_count;
    copy.face_capacity = mesh->face_count;
    return copy;
}

void g3d_mesh_need_skin(g3d_mesh *mesh)
{
    if (mesh->skin)
        return;
    mesh->skin_capacity = 0;
    G3D_RESERVE(mesh->skin, mesh->skin_capacity, mesh->vert_count + 1);
    memset(mesh->skin, 0, (size_t)mesh->skin_capacity * sizeof *mesh->skin);
}

int g3d_mesh_vertex(g3d_mesh *mesh, g3d_vec3 position)
{
    G3D_RESERVE(mesh->verts, mesh->vert_capacity, mesh->vert_count + 1);
    mesh->verts[mesh->vert_count] = position;
    if (mesh->skin) {
        G3D_RESERVE(mesh->skin, mesh->skin_capacity, mesh->vert_count + 1);
        memset(&mesh->skin[mesh->vert_count], 0, sizeof *mesh->skin);
    }
    return mesh->vert_count++;
}

int g3d_mesh_face(g3d_mesh *mesh, const int *vertices, int count, const g3d_face *like)
{
    /* `like` may live in the array that is about to move. */
    g3d_face face = like ? *like : (g3d_face){ .material = -1, .strip = -1 };
    G3D_RESERVE(mesh->corners, mesh->corner_capacity, mesh->corner_count + count);
    int first = mesh->corner_count, used = 0;
    for (int i = 0; i < count; i++) {
        if (used && mesh->corners[first + used - 1].vertex == vertices[i])
            continue;
        mesh->corners[first + used].vertex = vertices[i];
        mesh->corners[first + used].uv = g3d_v2(0, 0);
        used++;
    }
    while (used > 1 && mesh->corners[first + used - 1].vertex == mesh->corners[first].vertex)
        used--;
    if (used < 3)
        return -1;
    G3D_RESERVE(mesh->faces, mesh->face_capacity, mesh->face_count + 1);
    mesh->corner_count += used;
    face.first = first;
    face.count = used;
    face.selected = false;
    face.patch = 0;
    face.card = G3D_CARD_NONE;
    mesh->faces[mesh->face_count] = face;
    return mesh->face_count++;
}

void g3d_mesh_append(g3d_mesh *mesh, const g3d_mesh *other)
{
    int highest = 0;
    for (int f = 0; f < mesh->face_count; f++)
        highest = mesh->faces[f].patch > highest ? mesh->faces[f].patch : highest;
    if (other->skin)
        g3d_mesh_need_skin(mesh);
    int vert_base = mesh->vert_count, corner_base = mesh->corner_count;
    G3D_RESERVE(mesh->verts, mesh->vert_capacity, vert_base + other->vert_count);
    G3D_RESERVE(mesh->corners, mesh->corner_capacity, corner_base + other->corner_count);
    G3D_RESERVE(mesh->faces, mesh->face_capacity, mesh->face_count + other->face_count);
    for (int i = 0; i < other->vert_count; i++) {
        int v = g3d_mesh_vertex(mesh, other->verts[i]);
        if (other->skin)
            mesh->skin[v] = other->skin[i];
    }
    for (int i = 0; i < other->corner_count; i++) {
        g3d_corner corner = other->corners[i];
        corner.vertex += vert_base;
        mesh->corners[mesh->corner_count++] = corner;
    }
    for (int i = 0; i < other->face_count; i++) {
        g3d_face face = other->faces[i];
        face.first += corner_base;
        face.patch += face.patch ? highest : 0;
        mesh->faces[mesh->face_count++] = face;
    }
}

void g3d_mesh_remove_unused(g3d_mesh *mesh)
{
    int *remap = g3d_alloc((size_t)mesh->vert_count, sizeof *remap);
    for (int f = 0; f < mesh->face_count; f++)
        for (int i = 0; i < mesh->faces[f].count; i++)
            remap[mesh->corners[mesh->faces[f].first + i].vertex] = 1;
    int kept = 0;
    for (int v = 0; v < mesh->vert_count; v++) {
        if (!remap[v])
            continue;
        mesh->verts[kept] = mesh->verts[v];
        if (mesh->skin)
            mesh->skin[kept] = mesh->skin[v];
        remap[v] = kept++;
    }
    mesh->vert_count = kept;
    int corner_count = 0;
    for (int f = 0; f < mesh->face_count; f++) {
        g3d_face *face = &mesh->faces[f];
        for (int i = 0; i < face->count; i++) {
            g3d_corner corner = mesh->corners[face->first + i];
            corner.vertex = remap[corner.vertex];
            mesh->corners[corner_count + i] = corner;
        }
        face->first = corner_count;
        corner_count += face->count;
    }
    mesh->corner_count = corner_count;
    free(remap);
}

void g3d_mesh_flip(g3d_mesh *mesh)
{
    for (int f = 0; f < mesh->face_count; f++) {
        g3d_corner *c = mesh->corners + mesh->faces[f].first;
        for (int i = 0, j = mesh->faces[f].count - 1; i < j; i++, j--) {
            g3d_corner swap = c[i];
            c[i] = c[j];
            c[j] = swap;
        }
    }
}

static g3d_vec3 corner_position(const g3d_mesh *mesh, int corner)
{
    return mesh->verts[mesh->corners[corner].vertex];
}

g3d_vec3 g3d_face_area_normal(const g3d_mesh *mesh, int f)
{
    const g3d_face *face = &mesh->faces[f];
    g3d_vec3 origin = corner_position(mesh, face->first), sum = { 0, 0, 0 };
    for (int i = 1; i + 1 < face->count; i++)
        sum = g3d_add(sum, g3d_cross(g3d_sub(corner_position(mesh, face->first + i), origin),
                                     g3d_sub(corner_position(mesh, face->first + i + 1), origin)));
    return sum;
}

g3d_vec3 g3d_face_normal(const g3d_mesh *mesh, int face)
{
    return g3d_normalize(g3d_face_area_normal(mesh, face));
}

g3d_vec3 g3d_face_center(const g3d_mesh *mesh, int f)
{
    const g3d_face *face = &mesh->faces[f];
    g3d_vec3 sum = { 0, 0, 0 };
    for (int i = 0; i < face->count; i++)
        sum = g3d_add(sum, corner_position(mesh, face->first + i));
    return g3d_mul(sum, 1.0f / (float)face->count);
}

g3d_bounds g3d_mesh_bounds(const g3d_mesh *mesh)
{
    g3d_bounds bounds = g3d_bounds_empty();
    for (int i = 0; i < mesh->vert_count; i++)
        g3d_bounds_add(&bounds, mesh->verts[i]);
    return bounds;
}

double g3d_mesh_volume(const g3d_mesh *mesh)
{
    if (!mesh->vert_count)
        return 0;
    /* Measured from a point on the mesh, to keep precision far from the origin. */
    g3d_vec3 origin = mesh->verts[0];
    double volume = 0;
    for (int f = 0; f < mesh->face_count; f++) {
        const g3d_face *face = &mesh->faces[f];
        g3d_vec3 a = g3d_sub(corner_position(mesh, face->first), origin);
        for (int i = 1; i + 1 < face->count; i++) {
            g3d_vec3 b = g3d_sub(corner_position(mesh, face->first + i), origin);
            g3d_vec3 c = g3d_sub(corner_position(mesh, face->first + i + 1), origin);
            volume += g3d_dot(a, g3d_cross(b, c)) / 6.0;
        }
    }
    return volume;
}

g3d_vec3 *g3d_mesh_normals(const g3d_mesh *mesh)
{
    size_t corners = (size_t)mesh->corner_count;
    g3d_vec3 *normals = g3d_alloc(corners, sizeof *normals);
    g3d_vec3 *face_normals = g3d_alloc((size_t)mesh->face_count, sizeof *face_normals);
    float *weights = g3d_alloc(corners, sizeof *weights);
    int *owner = g3d_alloc(corners, sizeof *owner);
    int *start = g3d_alloc((size_t)mesh->vert_count + 1, sizeof *start);
    int *list = g3d_alloc(corners, sizeof *list);

    for (int f = 0; f < mesh->face_count; f++) {
        const g3d_face *face = &mesh->faces[f];
        face_normals[f] = g3d_face_normal(mesh, f);
        for (int i = 0; i < face->count; i++) {
            int c = face->first + i;
            g3d_vec3 p = corner_position(mesh, c);
            g3d_vec3 a = g3d_normalize(g3d_sub(corner_position(mesh, face->first + (i + 1) % face->count), p));
            g3d_vec3 b = g3d_normalize(
                g3d_sub(corner_position(mesh, face->first + (i + face->count - 1) % face->count), p));
            /* Large faces weigh more, so flats next to a bevel stay flat. */
            weights[c] = acosf(g3d_clamp(g3d_dot(a, b), -1, 1)) * g3d_length(g3d_face_area_normal(mesh, f));
            owner[c] = f;
            start[mesh->corners[c].vertex + 1]++;
        }
    }
    for (int v = 0; v < mesh->vert_count; v++)
        start[v + 1] += start[v];
    int *fill = g3d_copy(start, (size_t)mesh->vert_count + 1, sizeof *start);
    for (int c = 0; c < mesh->corner_count; c++)
        list[fill[mesh->corners[c].vertex]++] = c;

    float limit = cosf(g3d_radians(mesh->smooth_angle)) - 1e-5f;
    for (int c = 0; c < mesh->corner_count; c++) {
        int v = mesh->corners[c].vertex;
        g3d_vec3 own = face_normals[owner[c]], sum = { 0, 0, 0 };
        for (int i = start[v]; i < start[v + 1]; i++) {
            g3d_vec3 other = face_normals[owner[list[i]]];
            if (g3d_dot(own, other) >= limit)
                sum = g3d_add(sum, g3d_mul(other, weights[list[i]]));
        }
        normals[c] = g3d_normalize(sum);
        if (g3d_dot(normals[c], normals[c]) < 0.5f)
            normals[c] = g3d_dot(own, own) > 0.5f ? own : g3d_v3(0, 1, 0);
    }
    g3d_vec3 center, half;
    bool crown = g3d_mesh_crown(mesh, &center, &half);
    for (int c = 0; c < mesh->corner_count; c++) {
        int card = mesh->faces[owner[c]].card;
        if (card == G3D_CARD_UP)
            normals[c] = g3d_v3(0, 1, 0);
        if (card == G3D_CARD_ROUND && crown) {
            g3d_vec3 d = g3d_sub(corner_position(mesh, c), center);
            d = g3d_normalize(g3d_v3(d.x / (half.x * half.x), d.y / (half.y * half.y), d.z / (half.z * half.z)));
            /* Never turned away from the side it is seen from, or it would
               catch the light like the rim of a glass. */
            g3d_vec3 own = face_normals[owner[c]];
            d = g3d_normalize(g3d_add(d, g3d_mul(own, 0.3f + fmaxf(0, 0.1f - g3d_dot(d, own)))));
            if (g3d_dot(d, d) > 0.5f)
                normals[c] = d;
        }
    }
    free(fill);
    free(list);
    free(start);
    free(owner);
    free(weights);
    free(face_normals);
    return normals;
}

bool g3d_mesh_has_cards(const g3d_mesh *mesh)
{
    for (int f = 0; f < mesh->face_count; f++)
        if (mesh->faces[f].card)
            return true;
    return false;
}

bool g3d_mesh_crown(const g3d_mesh *mesh, g3d_vec3 *center, g3d_vec3 *half)
{
    g3d_bounds b = g3d_bounds_empty();
    bool any = false;
    for (int f = 0; f < mesh->face_count; f++)
        for (int i = 0; i < mesh->faces[f].count && mesh->faces[f].card == G3D_CARD_ROUND; i++) {
            g3d_bounds_add(&b, corner_position(mesh, mesh->faces[f].first + i));
            any = true;
        }
    if (!any)
        return false;
    g3d_vec3 size = g3d_sub(b.max, b.min);
    float least = fmaxf(0.05f * g3d_length(size), 1e-6f);
    *center = g3d_mul(g3d_add(b.min, b.max), 0.5f);
    *half = g3d_v3(fmaxf(size.x, least) / 2, fmaxf(size.y, least) / 2, fmaxf(size.z, least) / 2);
    return true;
}

static double cross2(const g3d_point2 *a, const g3d_point2 *b, const g3d_point2 *c)
{
    return (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
}

static bool same_point(const g3d_point2 *a, const g3d_point2 *b) { return a->x == b->x && a->y == b->y; }

void g3d_polygon_triangulate(const g3d_point2 *points, int n, int *out)
{
    int *ring = g3d_alloc((size_t)n, sizeof *ring);
    for (int i = 0; i < n; i++)
        ring[i] = i;
    /* Clip the ear with the shortest cut, for well-shaped triangles. */
    int left = n;
    while (left > 3) {
        int best = -1;
        double best_length = 0;
        for (int i = 0; i < left; i++) {
            const g3d_point2 *a = &points[ring[(i + left - 1) % left]], *b = &points[ring[i]];
            const g3d_point2 *c = &points[ring[(i + 1) % left]];
            if (cross2(a, b, c) <= 0)
                continue;
            double length = (c->x - a->x) * (c->x - a->x) + (c->y - a->y) * (c->y - a->y);
            if (best >= 0 && length >= best_length)
                continue;
            bool empty = true;
            for (int j = 2; j < left - 1 && empty; j++) {
                const g3d_point2 *p = &points[ring[(i + j) % left]];
                /* An outline with a hole passes twice through some points. */
                if (same_point(p, a) || same_point(p, b) || same_point(p, c))
                    continue;
                empty = !(cross2(a, b, p) >= 0 && cross2(b, c, p) >= 0 && cross2(c, a, p) >= 0);
            }
            if (empty) {
                best = i;
                best_length = length;
            }
        }
        if (best < 0)
            best = 0; /* degenerate outline: still produce the right count */
        *out++ = ring[(best + left - 1) % left];
        *out++ = ring[best];
        *out++ = ring[(best + 1) % left];
        memmove(ring + best, ring + best + 1, (size_t)(left - best - 1) * sizeof *ring);
        left--;
    }
    memcpy(out, ring, 3 * sizeof *out);
    free(ring);
}

void g3d_face_triangulate(const g3d_mesh *mesh, int f, int *out)
{
    const g3d_face *face = &mesh->faces[f];
    int n = face->count;
    if (n == 3) {
        out[0] = 0, out[1] = 1, out[2] = 2;
        return;
    }
    /* Flatten along the largest component of the normal, keeping orientation. */
    g3d_vec3 normal = g3d_face_area_normal(mesh, f);
    float ax = fabsf(normal.x), ay = fabsf(normal.y), az = fabsf(normal.z);
    g3d_point2 *points = g3d_alloc((size_t)n, sizeof *points);
    for (int i = 0; i < n; i++) {
        g3d_vec3 p = corner_position(mesh, face->first + i);
        g3d_vec2 flat = ax > ay && ax > az ? g3d_v2(normal.x > 0 ? p.y : -p.y, p.z)
                      : ay > az            ? g3d_v2(normal.y > 0 ? p.z : -p.z, p.x)
                                           : g3d_v2(normal.z > 0 ? p.x : -p.x, p.y);
        points[i].x = flat.x;
        points[i].y = flat.y;
    }
    g3d_polygon_triangulate(points, n, out);
    free(points);
}

int g3d_mesh_triangles(const g3d_mesh *mesh)
{
    return mesh->corner_count - 2 * mesh->face_count;
}

static unsigned edge_hash(int from, int to)
{
    return g3d_hash((uint32_t)from * 0x9e3779b1U ^ g3d_hash((uint32_t)to));
}

static int edge_end(const g3d_mesh *mesh, const g3d_edges *edges, int corner)
{
    return mesh->corners[g3d_corner_next(mesh, edges, corner)].vertex;
}

g3d_edges g3d_edges_new(const g3d_mesh *mesh)
{
    g3d_edges edges = { 0 };
    unsigned size = 16;
    while (size < (unsigned)mesh->corner_count * 2)
        size *= 2;
    edges.mask = size - 1;
    edges.slots = g3d_alloc(size, sizeof *edges.slots);
    edges.corner_face = g3d_alloc((size_t)mesh->corner_count, sizeof *edges.corner_face);
    for (int f = 0; f < mesh->face_count; f++)
        for (int i = 0; i < mesh->faces[f].count; i++)
            edges.corner_face[mesh->faces[f].first + i] = f;
    for (int c = 0; c < mesh->corner_count; c++) {
        int from = mesh->corners[c].vertex, to = edge_end(mesh, &edges, c);
        if (g3d_edges_find(&edges, mesh, from, to) >= 0) {
            edges.duplicates = true;
            continue;
        }
        unsigned slot = edge_hash(from, to) & edges.mask;
        while (edges.slots[slot])
            slot = (slot + 1) & edges.mask;
        edges.slots[slot] = c + 1;
    }
    return edges;
}

void g3d_edges_free(g3d_edges *edges)
{
    free(edges->slots);
    free(edges->corner_face);
}

int g3d_edges_find(const g3d_edges *edges, const g3d_mesh *mesh, int from, int to)
{
    for (unsigned slot = edge_hash(from, to) & edges->mask; edges->slots[slot]; slot = (slot + 1) & edges->mask) {
        int corner = edges->slots[slot] - 1;
        if (mesh->corners[corner].vertex == from && edge_end(mesh, edges, corner) == to)
            return corner;
    }
    return -1;
}

int g3d_corner_next(const g3d_mesh *mesh, const g3d_edges *edges, int corner)
{
    const g3d_face *face = &mesh->faces[edges->corner_face[corner]];
    return corner + 1 < face->first + face->count ? corner + 1 : face->first;
}

int g3d_corner_previous(const g3d_mesh *mesh, const g3d_edges *edges, int corner)
{
    const g3d_face *face = &mesh->faces[edges->corner_face[corner]];
    return corner > face->first ? corner - 1 : face->first + face->count - 1;
}

static int find_root(int *parent, int i)
{
    while (parent[i] != i)
        i = parent[i] = parent[parent[i]];
    return i;
}

g3d_check g3d_mesh_check(const g3d_mesh *mesh)
{
    g3d_check check = { 0 };
    g3d_edges edges = g3d_edges_new(mesh);
    int *parent = g3d_alloc((size_t)mesh->vert_count, sizeof *parent);
    for (int v = 0; v < mesh->vert_count; v++)
        parent[v] = v;
    for (int c = 0; c < mesh->corner_count; c++) {
        int from = mesh->corners[c].vertex, to = edge_end(mesh, &edges, c);
        if (g3d_edges_find(&edges, mesh, from, to) != c)
            check.bad_edges++;
        else if (g3d_edges_find(&edges, mesh, to, from) < 0)
            check.open_edges++;
        parent[find_root(parent, from)] = find_root(parent, to);
    }
    for (int v = 0; v < mesh->vert_count; v++)
        check.pieces += parent[v] == v;
    for (int f = 0; f < mesh->face_count; f++)
        check.degenerate_faces += g3d_length(g3d_face_area_normal(mesh, f)) < 1e-12f;
    check.volume = g3d_mesh_volume(mesh);
    free(parent);
    g3d_edges_free(&edges);
    return check;
}
