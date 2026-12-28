#include "cards.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

enum { MOST_CORNERS = 6 };

static float random_unit(uint32_t *state)
{
    *state = g3d_hash(*state + 0x9e3779b9U);
    return (float)(*state >> 8) / 16777216.0f;
}

static float turn(g3d_vec2 a, g3d_vec2 b, g3d_vec2 c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

static int left_first(const void *a, const void *b)
{
    const g3d_vec2 *p = a, *q = b;
    return p->x != q->x ? (p->x < q->x ? -1 : 1) : p->y < q->y ? -1 : p->y > q->y;
}

/* An outline with few corners around the visible part of a cell, because a
   phone pays for every see-through pixel it draws. Coordinates go from 0 to 1
   in the cell, with Y down. */
static int card_outline(const g3d_image *image, float cutoff, int cells, int cell, g3d_vec2 out[MOST_CORNERS])
{
    int width = image->width / cells, height = image->height / cells, count = 0;
    int left = cell % cells * width, top = cell / cells * height;
    g3d_vec2 *points = g3d_alloc((size_t)height * 4 + 4, sizeof *points);
    for (int y = 0; y < height; y++) {
        int first = -1, last = -1;
        for (int x = 0; x < width; x++)
            if (image->pixels[4 * ((size_t)(top + y) * (size_t)image->width + (size_t)(left + x)) + 3] >= 255 * cutoff) {
                first = first < 0 ? x : first;
                last = x;
            }
        for (int k = 0; k < 4 && first >= 0; k++)
            points[count++] = g3d_v2((float)(k & 1 ? last + 1 : first) / (float)width, (float)(y + (k >> 1)) / (float)height);
    }
    if (!count) {
        free(points);
        return 0;
    }
    /* The smallest outline that bends outwards everywhere. */
    qsort(points, (size_t)count, sizeof *points, left_first);
    g3d_vec2 *hull = g3d_alloc((size_t)count * 2 + 2, sizeof *hull);
    int n = 0;
    for (int pass = 0, start = 0; pass < 2; pass++) {
        for (int i = 0; i < count; i++) {
            g3d_vec2 p = points[pass ? count - 1 - i : i];
            while (n >= start + 2 && turn(hull[n - 2], hull[n - 1], p) <= 0)
                n--;
            hull[n++] = p;
        }
        start = --n;
    }
    free(points);
    /* Drop the side whose neighbours can be extended at the least cost. */
    while (n > MOST_CORNERS) {
        int best = -1;
        float best_area = FLT_MAX;
        g3d_vec2 best_point = { 0, 0 };
        for (int i = 0; i < n; i++) {
            g3d_vec2 a = hull[(i + n - 1) % n], b = hull[i], c = hull[(i + 1) % n], d = hull[(i + 2) % n];
            float dx = b.x - a.x, dy = b.y - a.y, ex = d.x - c.x, ey = d.y - c.y, cross = dx * ey - dy * ex;
            if (cross <= 1e-9f)
                continue;
            float t = ((c.x - a.x) * ey - (c.y - a.y) * ex) / cross;
            g3d_vec2 p = { a.x + dx * t, a.y + dy * t };
            float area = fabsf(turn(b, p, c));
            if (t >= 1 && p.x >= 0 && p.y >= 0 && p.x <= 1 && p.y <= 1 && area < best_area) {
                best = i;
                best_area = area;
                best_point = p;
            }
        }
        if (best < 0)
            break;
        hull[best] = best_point;
        int gone = (best + 1) % n;
        memmove(hull + gone, hull + gone + 1, (size_t)(n - gone - 1) * sizeof *hull);
        n--;
    }
    if (n > MOST_CORNERS) { /* nothing fits inside the cell: use all of it */
        static const g3d_vec2 square[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        memcpy(out, square, sizeof square);
        n = 4;
    } else {
        memcpy(out, hull, (size_t)n * sizeof *out);
    }
    free(hull);
    return n;
}

float g3d_empty_share(const g3d_image *image, float cutoff, const g3d_vec2 *uvs, int triangles)
{
    double empty = 0, total = 0;
    enum { STEPS = 12 };
    for (int t = 0; t < triangles; t++) {
        const g3d_vec2 *uv = uvs + 3 * t;
        float area = fabsf(turn(uv[0], uv[1], uv[2]));
        int hollow = 0, count = 0;
        for (int i = 0; i < STEPS; i++)
            for (int j = 0; i + j < STEPS; j++, count++) {
                float a = ((float)i + 0.33f) / STEPS, b = ((float)j + 0.33f) / STEPS, c = 1 - a - b;
                float u = uv[0].x * a + uv[1].x * b + uv[2].x * c, v = uv[0].y * a + uv[1].y * b + uv[2].y * c;
                int x = (int)((u - floorf(u)) * (float)image->width), y = (int)((v - floorf(v)) * (float)image->height);
                x = x < image->width ? x : image->width - 1;
                y = y < image->height ? y : image->height - 1;
                hollow += image->pixels[4 * ((size_t)y * (size_t)image->width + (size_t)x) + 3] < 255 * cutoff;
            }
        empty += area * hollow / count;
        total += area;
    }
    return total > 0 ? (float)(empty / total) : 0;
}

static g3d_vec3 random_direction(uint32_t *state)
{
    float y = 2 * random_unit(state) - 1, angle = 2 * G3D_PI * random_unit(state), r = sqrtf(1 - y * y);
    return g3d_v3(r * cosf(angle), y, r * sinf(angle));
}

static g3d_vec3 flat_against(g3d_vec3 v, g3d_vec3 normal) { return g3d_sub(v, g3d_mul(normal, g3d_dot(v, normal))); }

static g3d_vec2 in_image(g3d_vec2 p, int cell, int cells)
{
    return g3d_v2((p.x + (float)(cell % cells)) / (float)cells, (p.y + (float)(cell / cells)) / (float)cells);
}

bool g3d_scatter_cards(const g3d_scene *scene, const g3d_mesh *on, const g3d_scatter *o, g3d_mesh *out, float *empty)
{
    const g3d_material *material = &scene->materials[o->material];
    int map = material->maps[G3D_MAP_COLOR], drawings = o->cells * o->cells, usable = 0;
    if (map < 0 || material->alpha == G3D_OPAQUE)
        return g3d_fail("material '%s' has no see-through image; make one with 'cutout', or give 'material' a color_map and "
                        "alpha cutout", material->name);
    const g3d_image *image = scene->images[map];
    if (image->width < o->cells || image->height < o->cells)
        return g3d_fail("the image of '%s' is too small for %d cells", material->name, o->cells);
    float cutoff = material->alpha == G3D_MASK ? material->alpha_cutoff : 0.1f;
    g3d_vec2 (*outline)[MOST_CORNERS] = g3d_alloc((size_t)drawings, sizeof *outline);
    int *corners = g3d_alloc((size_t)drawings, sizeof *corners), *cell_of = g3d_alloc((size_t)drawings, sizeof *cell_of);
    for (int i = 0; i < drawings; i++) {
        g3d_vec2 found[MOST_CORNERS];
        if (o->last && (i < o->first || i > o->last))
            continue;
        int n = card_outline(image, cutoff, o->cells, i, found);
        if (n < 3)
            continue;
        memcpy(outline[usable], found, sizeof found);
        cell_of[usable] = i;
        corners[usable++] = n;
    }

    int triangles = 0, most = g3d_mesh_triangles(on);
    int *index = g3d_alloc((size_t)most * 3, sizeof *index);
    double *sum = g3d_alloc((size_t)most + 1, sizeof *sum);
    for (int f = 0; f < on->face_count; f++) {
        if (!on->faces[f].selected)
            continue;
        int first = on->faces[f].first, *local = index + 3 * triangles;
        g3d_face_triangulate(on, f, local);
        for (int t = 0; t < on->faces[f].count - 2; t++, triangles++) {
            g3d_vec3 p[3];
            for (int k = 0; k < 3; k++) {
                index[3 * triangles + k] = on->corners[first + index[3 * triangles + k]].vertex;
                p[k] = on->verts[index[3 * triangles + k]];
            }
            sum[triangles + 1] = sum[triangles] + g3d_length(g3d_cross(g3d_sub(p[1], p[0]), g3d_sub(p[2], p[0])));
        }
    }
    bool ok = usable && triangles && sum[triangles] > 0;
    if (!usable)
        g3d_fail("the image of '%s' has nothing visible in it", material->name);
    else if (!ok)
        g3d_fail("the shape has no surface to put cards on");
    g3d_bounds bounds = g3d_mesh_bounds(on);
    g3d_vec3 center = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f);
    float widest = 0.5f * fmaxf(bounds.max.x - bounds.min.x, bounds.max.z - bounds.min.z);
    uint32_t state = g3d_hash((uint32_t)o->seed + 77);
    g3d_vec2 *used = g3d_alloc((size_t)drawings * MOST_CORNERS * 3, sizeof *used);
    int used_count = 0, at = 0;
    for (int i = 0; i < usable; i++)
        for (int k = 1; k + 1 < corners[i]; k++) {
            used[used_count++] = in_image(outline[i][0], cell_of[i], o->cells);
            used[used_count++] = in_image(outline[i][k], cell_of[i], o->cells);
            used[used_count++] = in_image(outline[i][k + 1], cell_of[i], o->cells);
        }
    *empty = g3d_empty_share(image, cutoff, used, used_count / 3);
    free(used);
    for (int i = 0; i < o->count && ok; i++) {
        /* Equal steps through the area spread cards evenly without a pattern. */
        double along = sum[triangles] * ((double)i + random_unit(&state)) / o->count;
        g3d_vec3 p, p0, p1, p2, outward = { 0, 0, 0 };
        float reach = 0;
        for (int tries = 0; tries < 60; tries++) {
            if (tries || o->place == G3D_BRANCH) {
                along = sum[triangles] * random_unit(&state);
                at = 0;
            }
            while (at + 1 < triangles && sum[at + 1] <= along)
                at++;
            float a = sqrtf(random_unit(&state)), b = random_unit(&state);
            p0 = on->verts[index[3 * at]], p1 = on->verts[index[3 * at + 1]], p2 = on->verts[index[3 * at + 2]];
            p = g3d_add(g3d_mul(p0, 1 - a), g3d_add(g3d_mul(p1, a * (1 - b)), g3d_mul(p2, a * b)));
            outward = g3d_v3(p.x - center.x, 0, p.z - center.z);
            reach = g3d_length(outward);
            /* Short branches cover less, so a narrow top needs more of them. */
            if (o->place != G3D_BRANCH || random_unit(&state) * reach < 0.12f * widest)
                break;
        }
        g3d_vec3 face = g3d_normalize(g3d_cross(g3d_sub(p1, p0), g3d_sub(p2, p0))), normal, up;
        float size = o->size * (1 + o->vary * (2 * random_unit(&state) - 1)), base = 0.5f, inward = random_unit(&state);
        g3d_vec3 loose = random_direction(&state);
        int soft = G3D_CARD_FLAT;
        if (o->place == G3D_BRANCH) {
            float slope = 0.1f + 0.35f * inward;
            size = fminf(size, fmaxf(reach, 0.15f * widest) * (1.05f + 0.2f * loose.x));
            outward = reach > 1e-6f ? g3d_mul(outward, 1 / reach) : g3d_v3(1, 0, 0);
            up = g3d_normalize(g3d_v3(outward.x, -slope, outward.z));
            p = g3d_v3(center.x, p.y + slope * size, center.z);
            normal = g3d_normalize(flat_against(g3d_add(g3d_v3(0, 1, 0), g3d_mul(loose, 0.5f)), up));
            base = 0.02f;
            soft = G3D_CARD_ROUND;
        } else if (o->place == G3D_CROWN) {
            p = g3d_lerp(p, center, 0.4f * inward * inward);
            normal = g3d_normalize(g3d_add(g3d_normalize(g3d_sub(p, center)), g3d_mul(loose, 0.6f)));
            up = g3d_add(g3d_v3(0, 0.7f, 0), random_direction(&state));
            soft = G3D_CARD_ROUND;
        } else if (o->place == G3D_STAND) {
            float angle = (float)i * 2.3999632f;
            up = g3d_normalize(g3d_add(g3d_add(face, g3d_v3(0, 1, 0)), g3d_mul(loose, 0.25f)));
            normal = g3d_v3(cosf(angle), 0, sinf(angle));
            base = 0.02f;
            soft = G3D_CARD_UP;
        } else {
            normal = g3d_normalize(g3d_add(face, g3d_mul(loose, 0.2f)));
            up = fabsf(face.y) > 0.9f ? loose : g3d_add(g3d_v3(0, 1, 0), g3d_mul(loose, 0.5f));
            p = g3d_add(p, g3d_mul(face, (0.03f + 0.08f * inward) * size));
        }
        if (o->place == G3D_STAND)
            normal = g3d_normalize(flat_against(normal, up));
        else
            up = g3d_normalize(flat_against(up, normal));
        if (g3d_length(normal) < 0.5f || g3d_length(up) < 0.5f)
            continue;
        g3d_vec3 right = g3d_cross(up, normal);
        int drawing = (int)(random_unit(&state) * (float)usable) % usable, n = corners[drawing], ids[MOST_CORNERS];
        g3d_vec2 uv[MOST_CORNERS];
        for (int k = 0; k < n; k++) {
            /* The outline runs clockwise on screen, where Y points down. */
            g3d_vec2 corner = outline[drawing][n - 1 - k];
            float x = (corner.x - 0.5f) * size, y = (1 - corner.y - base) * size;
            uv[k] = in_image(corner, cell_of[drawing], o->cells);
            ids[k] = g3d_mesh_vertex(out, g3d_add(p, g3d_add(g3d_mul(right, x), g3d_mul(up, y))));
        }
        for (int back = 0; back < (soft == G3D_CARD_FLAT ? 1 : 2); back++) {
            int order[MOST_CORNERS];
            for (int k = 0; k < n; k++)
                order[k] = ids[back ? n - 1 - k : k];
            int f = g3d_mesh_face(out, order, n, NULL);
            if (f < 0)
                continue;
            out->faces[f].material = o->material;
            out->faces[f].card = soft;
            out->faces[f].patch = i + 1;
            out->faces[f].selected = true;
            for (int k = 0; k < out->faces[f].count; k++)
                out->corners[out->faces[f].first + k].uv = uv[back ? n - 1 - k : k];
        }
    }
    free(sum);
    free(index);
    free(cell_of);
    free(corners);
    free(outline);
    return ok;
}

void g3d_take_cards(g3d_mesh *mesh, float share, g3d_mesh *cards)
{
    int kept = 0;
    *cards = g3d_mesh_clone(mesh);
    cards->face_count = 0;
    float grow = powf(1 / g3d_clamp(share, 0.05f, 1), 0.4f);
    for (int f = 0; f < mesh->face_count; f++) {
        const g3d_face *face = &mesh->faces[f];
        if (!face->card) {
            mesh->faces[kept++] = *face;
            continue;
        }
        /* Multiples of the golden ratio pick an even mix out of any range. */
        float order = (float)face->patch * 0.61803399f;
        if (face->patch ? order - floorf(order) < share : share >= 0.2f)
            cards->faces[cards->face_count++] = *face;
    }
    mesh->face_count = kept;
    g3d_mesh_remove_unused(mesh);
    g3d_mesh_remove_unused(cards);
    bool *done = g3d_alloc((size_t)cards->vert_count, sizeof *done);
    for (int f = 0; f < cards->face_count && share < 1; f++) {
        const g3d_face *face = &cards->faces[f];
        g3d_vec3 center = g3d_face_center(cards, f);
        if (!face->patch || done[cards->corners[face->first].vertex])
            continue;
        for (int i = 0; i < face->count; i++) {
            int v = cards->corners[face->first + i].vertex;
            /* Standing cards grow from the ground up. */
            float from = cards->verts[v].y;
            cards->verts[v] = g3d_lerp(center, cards->verts[v], grow);
            if (face->card == G3D_CARD_UP && from < center.y)
                cards->verts[v].y = from;
            done[v] = true;
        }
    }
    free(done);
}

/* ---- Decals ---- */

typedef struct { g3d_vec3 at, p, normal; } decal_corner; /* `at` in the decal's own axes */

static float point_to_triangle(g3d_vec3 p, g3d_vec3 a, g3d_vec3 b, g3d_vec3 c)
{
    g3d_vec3 n = g3d_normalize(g3d_cross(g3d_sub(b, a), g3d_sub(c, a))), corner[3] = { a, b, c };
    float best = FLT_MAX;
    bool above = g3d_length(n) > 0.5f;
    for (int i = 0; i < 3; i++) {
        g3d_vec3 e = g3d_sub(corner[(i + 1) % 3], corner[i]), d = g3d_sub(p, corner[i]);
        above = above && g3d_dot(g3d_cross(e, d), n) >= 0;
        float t = g3d_clamp(g3d_dot(d, e) / fmaxf(g3d_dot(e, e), 1e-20f), 0, 1);
        best = fminf(best, g3d_length(g3d_sub(d, g3d_mul(e, t))));
    }
    return above ? fabsf(g3d_dot(g3d_sub(p, a), n)) : best;
}

static int clip(decal_corner *corners, int count, int axis, float sign, float limit)
{
    decal_corner out[16];
    int kept = 0;
    for (int i = 0; i < count; i++) {
        const decal_corner *a = &corners[i], *b = &corners[(i + 1) % count];
        float da = limit - sign * g3d_axis(a->at, axis), db = limit - sign * g3d_axis(b->at, axis);
        if (da >= 0)
            out[kept++] = *a;
        if ((da > 0 && db < 0) || (da < 0 && db > 0)) {
            float t = da / (da - db);
            out[kept].at = g3d_lerp(a->at, b->at, t);
            out[kept].p = g3d_lerp(a->p, b->p, t);
            out[kept++].normal = g3d_lerp(a->normal, b->normal, t);
        }
    }
    memcpy(corners, out, (size_t)kept * sizeof *out);
    return kept;
}

bool g3d_lay_decal(const g3d_mesh *on, const g3d_decal *o, g3d_mesh *out)
{
    int most = 0;
    for (int f = 0; f < on->face_count; f++)
        most = on->faces[f].count > most ? on->faces[f].count : most;
    int *local = g3d_alloc((size_t)most * 3 + 3, sizeof *local);
    g3d_vec3 facing = { 0, 0, 0 };
    if (o->direction) {
        facing = g3d_normalize(*o->direction);
    } else {
        float nearest = FLT_MAX;
        for (int f = 0; f < on->face_count; f++) {
            if (on->faces[f].card)
                continue;
            g3d_face_triangulate(on, f, local);
            for (int t = 0; t < on->faces[f].count - 2; t++) {
                g3d_vec3 p[3];
                for (int k = 0; k < 3; k++)
                    p[k] = on->verts[on->corners[on->faces[f].first + local[3 * t + k]].vertex];
                float distance = point_to_triangle(o->at, p[0], p[1], p[2]);
                if (distance < nearest) {
                    nearest = distance;
                    facing = g3d_face_normal(on, f);
                }
            }
        }
    }
    g3d_vec3 up = flat_against(fabsf(facing.y) > 0.99f ? g3d_v3(0, 0, facing.y > 0 ? -1.0f : 1.0f) : g3d_v3(0, 1, 0), facing);
    up = g3d_normalize(up);
    g3d_vec3 right = g3d_cross(up, facing);
    float c = cosf(g3d_radians(o->turn)), s = sinf(g3d_radians(o->turn));
    g3d_vec3 turned = g3d_add(g3d_mul(right, c), g3d_mul(up, s));
    up = g3d_sub(g3d_mul(up, c), g3d_mul(right, s));
    right = turned;

    g3d_vec3 *normals = g3d_mesh_normals(on);
    out->smooth_angle = on->smooth_angle;
    for (int f = 0; f < on->face_count; f++) {
        /* Skip the far side, and faces so steep that the image would smear. */
        if (on->faces[f].card || g3d_dot(g3d_face_normal(on, f), facing) < 0.3f)
            continue;
        g3d_face_triangulate(on, f, local);
        for (int t = 0; t < on->faces[f].count - 2; t++) {
            decal_corner corners[16];
            int count = 3;
            for (int k = 0; k < 3; k++) {
                int at = on->faces[f].first + local[3 * t + k];
                g3d_vec3 d = g3d_sub(on->verts[on->corners[at].vertex], o->at);
                corners[k].p = on->verts[on->corners[at].vertex];
                corners[k].at = g3d_v3(g3d_dot(d, right), g3d_dot(d, up), g3d_dot(d, facing));
                corners[k].normal = normals[at];
            }
            const float limits[3] = { o->width / 2, o->height / 2, o->depth };
            for (int side = 0; side < 6 && count; side++)
                count = clip(corners, count, side / 2, side & 1 ? -1.0f : 1.0f, limits[side / 2]);
            if (count < 3)
                continue;
            int ids[16];
            for (int k = 0; k < count; k++) {
                g3d_vec3 p = g3d_add(corners[k].p, g3d_mul(g3d_normalize(corners[k].normal), o->offset));
                ids[k] = -1;
                for (int v = 0; v < out->vert_count && ids[k] < 0; v++)
                    if (g3d_length(g3d_sub(out->verts[v], p)) < 1e-3f * o->offset + 1e-6f)
                        ids[k] = v;
                if (ids[k] < 0)
                    ids[k] = g3d_mesh_vertex(out, p);
            }
            int face = g3d_mesh_face(out, ids, count, NULL);
            if (face < 0)
                continue;
            out->faces[face].material = o->material;
            out->faces[face].card = G3D_CARD_FLAT;
            out->faces[face].selected = true;
            for (int i = 0; i < out->faces[face].count; i++) {
                g3d_corner *corner = &out->corners[out->faces[face].first + i];
                int k = 0;
                while (ids[k] != corner->vertex)
                    k++;
                float x = g3d_clamp(corners[k].at.x / o->width + 0.5f, 0, 1), y = g3d_clamp(0.5f - corners[k].at.y / o->height, 0, 1);
                corner->uv = g3d_v2(o->uv_min.x + (o->uv_max.x - o->uv_min.x) * x, o->uv_min.y + (o->uv_max.y - o->uv_min.y) * y);
            }
        }
    }
    free(normals);
    free(local);
    return out->face_count || g3d_fail("the decal does not reach the surface; move 'at' onto it or raise 'depth'");
}
