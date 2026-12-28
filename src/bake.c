#include "bake.h"

#include "surface.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

/* ---- Ray casting with a tree of boxes ---- */

typedef struct { g3d_vec3 a, ab, ac; int part, triangle; } ray_triangle;
typedef struct { g3d_bounds bounds; int first, count; } ray_node; /* count 0: children at first and first + 1 */
typedef struct { ray_triangle *triangles; ray_node *nodes; int node_count; } ray_tree;
typedef struct { float distance, u, v; const ray_triangle *triangle; bool back; } ray_hit;

static int sort_axis;

static int by_center(const void *x, const void *y)
{
    const ray_triangle *a = x, *b = y;
    float ca = 3 * g3d_axis(a->a, sort_axis) + g3d_axis(a->ab, sort_axis) + g3d_axis(a->ac, sort_axis);
    float cb = 3 * g3d_axis(b->a, sort_axis) + g3d_axis(b->ab, sort_axis) + g3d_axis(b->ac, sort_axis);
    if (ca != cb)
        return ca < cb ? -1 : 1;
    /* A fixed order for ties keeps results the same on every system. */
    return a->part != b->part ? a->part - b->part : a->triangle - b->triangle;
}

static g3d_bounds triangle_bounds(const ray_triangle *t)
{
    g3d_bounds b = g3d_bounds_empty();
    g3d_bounds_add(&b, t->a);
    g3d_bounds_add(&b, g3d_add(t->a, t->ab));
    g3d_bounds_add(&b, g3d_add(t->a, t->ac));
    return b;
}

static void bounds_join(g3d_bounds *b, const g3d_bounds *other)
{
    g3d_bounds_add(b, other->min);
    g3d_bounds_add(b, other->max);
}

static float bounds_area(const g3d_bounds *b)
{
    g3d_vec3 s = g3d_sub(b->max, b->min);
    return s.x * s.y + s.y * s.z + s.z * s.x;
}

/* Splits where rays will have the least to test, which matters because assets
   mix very large and very small triangles. `cost` is scratch space. */
static void build_node(ray_tree *tree, int index, int first, int count, int depth, float *cost)
{
    ray_node *node = &tree->nodes[index];
    ray_triangle *triangles = tree->triangles + first;
    node->bounds = g3d_bounds_empty();
    for (int i = 0; i < count; i++) {
        g3d_bounds b = triangle_bounds(&triangles[i]);
        bounds_join(&node->bounds, &b);
    }
    node->first = first;
    node->count = count;
    if (count <= 2)
        return;
    int half = count / 2, axis = 0;
    float best = FLT_MAX;
    for (int a = 0; a < 3; a++) {
        sort_axis = a;
        qsort(triangles, (size_t)count, sizeof *triangles, by_center);
        g3d_bounds side = g3d_bounds_empty();
        for (int i = 0; i < count - 1; i++) {
            g3d_bounds b = triangle_bounds(&triangles[i]);
            bounds_join(&side, &b);
            cost[i + 1] = bounds_area(&side) * (float)(i + 1);
        }
        side = g3d_bounds_empty();
        for (int i = count - 1; i > 0; i--) {
            g3d_bounds b = triangle_bounds(&triangles[i]);
            bounds_join(&side, &b);
            float total = cost[i] + bounds_area(&side) * (float)(count - i);
            if (total < best) {
                best = total;
                axis = a;
                half = i;
            }
        }
    }
    if (depth > 32) /* keeps the tree within the stack used by cast */
        half = count / 2;
    sort_axis = axis;
    qsort(triangles, (size_t)count, sizeof *triangles, by_center);
    node->first = tree->node_count;
    node->count = 0;
    tree->node_count += 2;
    int children = node->first;
    build_node(tree, children, first, half, depth + 1, cost);
    build_node(tree, children + 1, first + half, count - half, depth + 1, cost);
}

/* Leaves and decals let light through, so they can be left out. */
static ray_tree tree_new(const g3d_model *model, const g3d_scene *solid_only)
{
    int count = g3d_model_triangles(model), used = 0;
    ray_tree tree = { g3d_alloc((size_t)count, sizeof *tree.triangles), g3d_alloc((size_t)count * 2 + 1, sizeof *tree.nodes), 1 };
    for (int p = 0; p < model->part_count; p++) {
        const g3d_part *part = &model->parts[p];
        if (solid_only && part->material >= 0 && solid_only->materials[part->material].alpha != G3D_OPAQUE)
            continue;
        for (int t = 0; t < part->index_count / 3; t++) {
            g3d_vec3 a = part->vertices[part->indices[3 * t]].position;
            ray_triangle triangle = { a, g3d_sub(part->vertices[part->indices[3 * t + 1]].position, a),
                                      g3d_sub(part->vertices[part->indices[3 * t + 2]].position, a), p, t };
            tree.triangles[used++] = triangle;
        }
    }
    float *cost = g3d_alloc((size_t)count + 1, sizeof *cost);
    if (used)
        build_node(&tree, 0, 0, used, 0, cost);
    else
        tree.nodes[0].count = 1, tree.nodes[0].bounds = g3d_bounds_empty();
    free(cost);
    return tree;
}

static void tree_free(ray_tree *tree)
{
    free(tree->triangles);
    free(tree->nodes);
}

/* Plain comparisons, because fminf and fmaxf are function calls that would
   double the baking time. */
static float smaller(float a, float b) { return a < b ? a : b; }
static float larger(float a, float b) { return a > b ? a : b; }

/* Where a ray enters a box, or FLT_MAX when it misses. */
static float enter_box(const g3d_bounds *b, g3d_vec3 o, g3d_vec3 inverse, float limit)
{
    float x0 = (b->min.x - o.x) * inverse.x, x1 = (b->max.x - o.x) * inverse.x;
    float y0 = (b->min.y - o.y) * inverse.y, y1 = (b->max.y - o.y) * inverse.y;
    float z0 = (b->min.z - o.z) * inverse.z, z1 = (b->max.z - o.z) * inverse.z;
    float near = larger(larger(smaller(x0, x1), smaller(y0, y1)), larger(smaller(z0, z1), 0));
    float far = smaller(smaller(larger(x0, x1), larger(y0, y1)), smaller(larger(z0, z1), limit));
    /* Flat boxes need a little room for rounding. */
    return near <= far * 1.00001f + 1e-7f ? near : FLT_MAX;
}

typedef enum { HIT_ANY, HIT_FRONT } hit_kind;

/* The nearest hit closer than `limit`. */
static bool cast(const ray_tree *tree, g3d_vec3 origin, g3d_vec3 direction, float limit, hit_kind kind, ray_hit *hit)
{
    struct { int node; float distance; } stack[64];
    int depth = 0;
    g3d_vec3 inverse = g3d_v3(1 / (direction.x != 0 ? direction.x : 1e-20f), 1 / (direction.y != 0 ? direction.y : 1e-20f),
                              1 / (direction.z != 0 ? direction.z : 1e-20f));
    hit->triangle = NULL;
    hit->distance = limit;
    stack[depth].node = 0;
    stack[depth++].distance = enter_box(&tree->nodes[0].bounds, origin, inverse, limit);
    while (depth) {
        depth--;
        if (stack[depth].distance > hit->distance)
            continue;
        const ray_node *node = &tree->nodes[stack[depth].node];
        if (!node->count) {
            int near = node->first, far = near + 1;
            float a = enter_box(&tree->nodes[near].bounds, origin, inverse, hit->distance);
            float b = enter_box(&tree->nodes[far].bounds, origin, inverse, hit->distance);
            if (b < a) {
                float swap = a;
                a = b;
                b = swap;
                near = far;
                far = node->first;
            }
            if (b < FLT_MAX) {
                stack[depth].node = far;
                stack[depth++].distance = b;
            }
            if (a < FLT_MAX) {
                stack[depth].node = near;
                stack[depth++].distance = a;
            }
            continue;
        }
        for (int i = node->first; i < node->first + node->count; i++) {
            const ray_triangle *t = &tree->triangles[i];
            g3d_vec3 p = g3d_cross(direction, t->ac);
            float det = g3d_dot(t->ab, p);
            if (fabsf(det) < 1e-20f || (kind == HIT_FRONT && det < 0))
                continue;
            g3d_vec3 s = g3d_sub(origin, t->a), q = g3d_cross(s, t->ab);
            float u = g3d_dot(s, p) / det, v = g3d_dot(direction, q) / det, distance = g3d_dot(t->ac, q) / det;
            if (u < -1e-5f || v < -1e-5f || u + v > 1.00001f || distance < 0 || distance >= hit->distance)
                continue;
            ray_hit found = { distance, u, v, t, det < 0 };
            *hit = found;
        }
    }
    return hit->triangle != NULL;
}

/* ---- Shadows and edges ---- */

static float random_unit(uint32_t *state)
{
    *state = g3d_hash(*state + 0x9e3779b9U);
    return (float)(*state >> 8) / 16777216.0f;
}

enum { MOST_SAMPLES = 256 };

/* Directions around +Z, more often close to it, spread evenly. */
typedef struct { int count; g3d_vec3 direction[MOST_SAMPLES]; } ray_fan;

static ray_fan fan_new(int count)
{
    ray_fan fan = { .count = count < MOST_SAMPLES ? count : MOST_SAMPLES };
    for (int i = 0; i < fan.count; i++) {
        float r2 = ((float)i + 0.5f) / (float)fan.count, r = sqrtf(r2), angle = 2 * G3D_PI * (float)i * 0.61803399f;
        fan.direction[i] = g3d_v3(r * cosf(angle), r * sinf(angle), sqrtf(1 - r2));
    }
    return fan;
}

/* Axes with `n` as Z, turned by a share of a full circle. */
static void turned_axes(g3d_vec3 n, float turn, g3d_vec3 axes[3])
{
    g3d_vec3 t = g3d_normalize(g3d_cross(n, fabsf(n.y) < 0.9f ? g3d_v3(0, 1, 0) : g3d_v3(1, 0, 0)));
    g3d_vec3 b = g3d_cross(n, t);
    float c = cosf(2 * G3D_PI * turn), s = sinf(2 * G3D_PI * turn);
    axes[0] = g3d_add(g3d_mul(t, c), g3d_mul(b, s));
    axes[1] = g3d_sub(g3d_mul(b, c), g3d_mul(t, s));
    axes[2] = n;
}

static g3d_vec3 along_axes(const g3d_vec3 axes[3], g3d_vec3 d)
{
    return g3d_add(g3d_mul(axes[2], d.z), g3d_add(g3d_mul(axes[0], d.x), g3d_mul(axes[1], d.y)));
}

/* Share of the light that reaches a point: 1 is open, 0 is shut in. `buried`
   is set for points inside another object. */
static float openness(const ray_tree *tree, g3d_vec3 p, g3d_vec3 n, const ray_fan *fan, float reach, float turn, bool *buried)
{
    int samples = fan->count;
    float blocked = 0;
    int backs = 0;
    g3d_vec3 origin = g3d_add(p, g3d_mul(n, reach * 0.002f)), axes[3];
    turned_axes(n, turn, axes);
    for (int i = 0; i < samples; i++) {
        ray_hit hit;
        if (!cast(tree, origin, along_axes(axes, fan->direction[i]), reach, HIT_ANY, &hit))
            continue;
        backs += hit.back;
        blocked += 1 - (hit.distance / reach) * (hit.distance / reach);
    }
    if (buried)
        *buried = backs * 2 > samples;
    return 1 - blocked / (float)samples;
}

/* How close a point is to an outward edge: rays sent into the solid leave it
   again soon only near edges. */
static float edginess(const ray_tree *tree, g3d_vec3 p, g3d_vec3 n, const ray_fan *fan, float width, float turn)
{
    int samples = fan->count;
    float out = 0;
    g3d_vec3 in = g3d_mul(n, -1), origin = g3d_add(p, g3d_mul(in, width * 0.01f)), axes[3];
    turned_axes(in, turn, axes);
    for (int i = 0; i < samples; i++) {
        ray_hit hit;
        if (cast(tree, origin, along_axes(axes, fan->direction[i]), width, HIT_ANY, &hit) && hit.back)
            out += 1 - hit.distance / width;
    }
    return g3d_clamp(out / (float)samples * 3, 0, 1);
}

void g3d_shade_vertices(const g3d_scene *scene, g3d_model *model, float strength, float reach)
{
    ray_tree tree = tree_new(model, scene);
    ray_fan fan = fan_new(64);
    for (int p = 0; p < model->part_count; p++) {
        g3d_part *part = &model->parts[p];
        for (int t = 0; t < part->index_count; t += 3) {
            g3d_vertex *v[3];
            g3d_vec3 center = { 0, 0, 0 };
            float sum = 0;
            float before[3];
            bool hidden[3];
            int seen = 0;
            for (int i = 0; i < 3; i++) {
                v[i] = &part->vertices[part->indices[t + i]];
                center = g3d_add(center, g3d_mul(v[i]->position, 1 / 3.0f));
            }
            for (int i = 0; i < 3; i++) {
                /* Just inside the triangle, away from the faces beside it. */
                g3d_vec3 at = g3d_lerp(v[i]->position, center, 0.02f);
                before[i] = v[i]->shade;
                v[i]->shade = openness(&tree, at, v[i]->normal, &fan, reach, 0, &hidden[i]);
                if (!hidden[i]) {
                    sum += v[i]->shade;
                    seen++;
                }
            }
            /* A corner inside another object would darken the visible part too. */
            for (int i = 0; i < 3; i++) {
                float light = hidden[i] && seen ? sum / (float)seen : v[i]->shade;
                v[i]->shade = before[i] * (1 - strength * (1 - light));
            }
        }
    }
    /* Equal corners must agree, or the surface would show its triangles. */
    for (int p = 0; p < model->part_count; p++) {
        g3d_part *part = &model->parts[p];
        size_t size = 16;
        while (size < (size_t)part->vertex_count * 2)
            size *= 2;
        int *slots = g3d_alloc(size, sizeof *slots), *same = g3d_alloc((size_t)part->vertex_count, sizeof *same);
        float *sum = g3d_alloc((size_t)part->vertex_count, sizeof *sum);
        int *count = g3d_alloc((size_t)part->vertex_count, sizeof *count);
        for (int i = 0; i < part->vertex_count; i++) {
            const g3d_vertex *v = &part->vertices[i];
            uint32_t key[6], h = 0;
            memcpy(key, v, sizeof key); /* position and normal */
            for (int k = 0; k < 6; k++)
                h = g3d_hash(h ^ key[k]);
            size_t slot = h & (size - 1);
            while (slots[slot] && memcmp(&part->vertices[slots[slot] - 1], v, sizeof key))
                slot = (slot + 1) & (size - 1);
            if (!slots[slot])
                slots[slot] = i + 1;
            same[i] = slots[slot] - 1;
            sum[same[i]] += v->shade;
            count[same[i]]++;
        }
        for (int i = 0; i < part->vertex_count; i++)
            part->vertices[i].shade = sum[same[i]] / (float)count[same[i]];
        free(count);
        free(sum);
        free(same);
        free(slots);
    }
    tree_free(&tree);
}

/* ---- Baking textures ---- */

typedef struct {
    float color[3], occlusion, roughness, metallic; /* linear */
    g3d_vec3 normal;                                /* tangent space */
    bool filled;
} texel;

typedef struct {
    const g3d_scene *scene;
    const g3d_model *high;
    const g3d_bake_options *options;
    ray_tree tree;
    ray_fan fan;
    float wear[3], dirt[3];
    float grain; /* size of the noise that breaks up wear and dirt */
    int points, misses;
} baker;

/* The simple model's surface at a point: position, and the frame that viewers
   use for normal maps, not normalised. */
typedef struct { g3d_vec3 position, n, t, b; } frame;

static float smooth_step(float from, float to, float x)
{
    x = g3d_clamp((x - from) / (to - from), 0, 1);
    return x * x * (3 - 2 * x);
}

static void blend(texel *out, const float color[3], float metallic, float roughness, float amount)
{
    for (int i = 0; i < 3; i++)
        out->color[i] += (color[i] - out->color[i]) * amount;
    out->metallic += (metallic - out->metallic) * amount;
    out->roughness += (roughness - out->roughness) * amount;
}

/* The detailed model across from a point: material, normal in the simple
   model's frame, and where it was hit. */
static bool look_across(const baker *k, const frame *f, g3d_sample *s, g3d_vec3 *local, g3d_vec3 *at, g3d_vec3 *face)
{
    g3d_vec3 up = g3d_normalize(f->n);
    float distance = k->options->distance;
    ray_hit hit;
    if (!cast(&k->tree, g3d_add(f->position, g3d_mul(up, distance)), g3d_mul(up, -1), 2 * distance, HIT_FRONT, &hit))
        return false;
    const g3d_part *part = &k->high->parts[hit.triangle->part];
    const unsigned *index = part->indices + 3 * hit.triangle->triangle;
    const float w[3] = { 1 - hit.u - hit.v, hit.u, hit.v };
    g3d_vec2 uv = { 0, 0 };
    for (int i = 0; i < 3; i++) {
        uv.x += part->vertices[index[i]].uv.x * w[i];
        uv.y += part->vertices[index[i]].uv.y * w[i];
    }
    g3d_sample_material(k->scene, part->material, uv, s);
    g3d_vec3 normal = g3d_sample_normal(k->scene, part, index, w, uv, true);
    *at = g3d_add(f->position, g3d_mul(up, distance - hit.distance));
    *face = g3d_normalize(g3d_cross(hit.triangle->ab, hit.triangle->ac));

    /* Undo exactly what a viewer does: normal = x t + y b + z n. */
    g3d_vec3 bn = g3d_cross(f->b, f->n);
    float det = g3d_dot(f->t, bn);
    *local = g3d_v3(0, 0, 1);
    if (fabsf(det) > 1e-8f) {
        g3d_vec3 v = g3d_v3(g3d_dot(normal, bn), g3d_dot(normal, g3d_cross(f->n, f->t)), g3d_dot(normal, g3d_cross(f->t, f->b)));
        *local = g3d_normalize(g3d_mul(v, det < 0 ? -1.0f : 1.0f));
        local->z = fmaxf(local->z, 0.02f); /* a map cannot point into the surface */
    }
    return true;
}

/* Shadow, dirt and wear at a point of the detailed surface. */
static void age_texel(const baker *k, g3d_vec3 at, g3d_vec3 face, uint32_t seed, texel *out)
{
    const g3d_bake_options *o = k->options;
    float turn = random_unit(&seed), light = 1;
    if (o->shadow > 0 || o->dirt > 0)
        light = openness(&k->tree, at, face, &k->fan, o->shadow_reach, turn, NULL);
    out->occlusion *= 1 - o->shadow * (1 - light);
    if (o->dirt <= 0 && o->wear <= 0)
        return;
    g3d_vec3 q = g3d_mul(at, 1 / k->grain);
    float noise = 0.6f * g3d_noise(q, o->seed) + 0.4f * g3d_noise(g3d_mul(q, 2.7f), o->seed + 1) +
                  0.3f * g3d_noise(g3d_mul(q, 7.3f), o->seed + 2);
    noise = g3d_clamp(0.5f + 0.8f * noise, 0, 1);
    if (o->dirt > 0) {
        float amount = smooth_step(0.95f - 0.75f * o->dirt, 1.25f - 0.5f * o->dirt, 1.5f * (1 - light) + 0.55f * noise);
        blend(out, k->dirt, 0, larger(out->roughness, 0.85f), 0.85f * amount);
    }
    if (o->wear > 0) {
        float edge = edginess(&k->tree, at, face, &k->fan, o->edge, turn), worn[3];
        float amount = smooth_step(0.9f - 0.8f * o->wear, 1.1f - 0.7f * o->wear, edge * (0.15f + 1.1f * noise));
        bool own = o->own_wear_color; /* polished metal, or the paler inside of anything else */
        for (int i = 0; i < 3; i++)
            worn[i] = !own ? k->wear[i] : 1 - (1 - out->color[i]) * (out->metallic > 0.5f ? 0.65f : 0.75f);
        blend(out, worn, own ? out->metallic : o->wear_metallic,
              !own ? o->wear_roughness : out->metallic > 0.5f ? 0.6f * out->roughness : larger(out->roughness, 0.7f), amount);
    }
}

enum { FINE = 4 }; /* samples across a texel, so that fine grain averages out instead of flickering */

static void bake_triangle(baker *k, const g3d_part *part, const unsigned *index, texel *texels, int size, float margin)
{
    const g3d_vertex *v[3] = { &part->vertices[index[0]], &part->vertices[index[1]], &part->vertices[index[2]] };
    g3d_vec2 c[3];
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = 0, y1 = 0, room[3];
    for (int i = 0; i < 3; i++) {
        c[i] = g3d_v2(v[i]->uv.x * (float)size, v[i]->uv.y * (float)size);
        x0 = fminf(x0, c[i].x), y0 = fminf(y0, c[i].y);
        x1 = fmaxf(x1, c[i].x), y1 = fmaxf(y1, c[i].y);
    }
    float area = (c[1].x - c[0].x) * (c[2].y - c[0].y) - (c[1].y - c[0].y) * (c[2].x - c[0].x);
    if (fabsf(area) < 1e-9f)
        return;
    for (int i = 0; i < 3; i++) {
        g3d_vec2 s = c[(i + 1) % 3], e = c[(i + 2) % 3];
        room[i] = -1e-4f - margin * hypotf(e.x - s.x, e.y - s.y) / fabsf(area);
    }
    float side = v[0]->tangent[3] < 0 ? -1.0f : 1.0f;
    for (int y = (int)fmaxf(y0 - 1, 0); y < size && (float)y < y1 + 1; y++)
        for (int x = (int)fmaxf(x0 - 1, 0); x < size && (float)x < x1 + 1; x++) {
            texel *out = &texels[(size_t)y * (size_t)size + (size_t)x], sum = { { 0, 0, 0 }, 0, 0, 0, { 0, 0, 0 }, false };
            if (out->filled)
                continue;
            g3d_vec3 at = { 0, 0, 0 }, face = { 0, 0, 0 };
            float nearest = FLT_MAX;
            int found = 0;
            bool in = true;
            for (int j = -1; j < FINE * FINE && in; j++) { /* -1 is the middle, which decides whether the texel is ours */
                float px = (float)x + (j < 0 ? 0.5f : ((float)(j % FINE) + 0.5f) / FINE), w[3];
                float py = (float)y + (j < 0 ? 0.5f : ((float)(j / FINE) + 0.5f) / FINE), total = 0;
                for (int i = 0; i < 3; i++) {
                    g3d_vec2 s = c[(i + 1) % 3], e = c[(i + 2) % 3];
                    w[i] = ((e.x - s.x) * (py - s.y) - (e.y - s.y) * (px - s.x)) / area;
                    in = in && (j >= 0 || w[i] >= room[i]);
                    w[i] = larger(w[i], 0); /* stay on the triangle */
                    total += w[i];
                }
                if (j < 0 || !in)
                    continue;
                frame f = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
                for (int i = 0; i < 3; i++) {
                    const float *t = v[i]->tangent;
                    f.position = g3d_add(f.position, g3d_mul(v[i]->position, w[i] / total));
                    f.n = g3d_add(f.n, g3d_mul(v[i]->normal, w[i] / total));
                    f.t = g3d_add(f.t, g3d_mul(g3d_v3(t[0], t[1], t[2]), w[i] / total));
                }
                f.b = g3d_mul(g3d_cross(f.n, f.t), side);
                g3d_sample s;
                g3d_vec3 local, hit_at, hit_face;
                if (!look_across(k, &f, &s, &local, &hit_at, &hit_face))
                    continue;
                for (int i = 0; i < 3; i++)
                    sum.color[i] += s.color[i];
                sum.occlusion += s.occlusion;
                sum.roughness += s.roughness * s.roughness * s.roughness * s.roughness;
                sum.metallic += s.metallic;
                sum.normal = g3d_add(sum.normal, local);
                found++;
                float off = fabsf(px - (float)x - 0.5f) + fabsf(py - (float)y - 0.5f);
                if (off < nearest) {
                    nearest = off;
                    at = hit_at;
                    face = hit_face;
                }
            }
            if (!in)
                continue;
            k->points++;
            if (!found) {
                k->misses++;
                continue;
            }
            float share = 1 / (float)found, length = g3d_length(sum.normal) * share;
            for (int i = 0; i < 3; i++)
                out->color[i] = sum.color[i] * share;
            out->occlusion = sum.occlusion * share;
            out->metallic = sum.metallic * share;
            /* Relief too fine for this texture still scatters light, so it
               becomes roughness: the more normals disagree, the shorter
               their average. */
            float scatter = (1 - length) / larger(length, 0.1f);
            out->roughness = sqrtf(sqrtf(smaller(sum.roughness * share + 2 * scatter, 1)));
            out->normal = g3d_normalize(sum.normal);
            out->filled = true;
            age_texel(k, at, face, (uint32_t)(y * size + x), out);
        }
}

/* Grows each piece outwards, so that smaller versions of the texture do not
   pick up empty pixels at its border. */
static void spread_borders(texel *texels, int size)
{
    size_t total = (size_t)size * (size_t)size;
    int *edge = g3d_alloc(total, sizeof *edge), *next = g3d_alloc(total, sizeof *next), count = 0;
    for (size_t i = 0; i < total; i++)
        if (texels[i].filled)
            edge[count++] = (int)i;
    while (count) {
        int found = 0;
        for (int i = 0; i < count; i++) {
            int x = edge[i] % size, y = edge[i] / size;
            static const int steps[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
            for (int s = 0; s < 4; s++) {
                int nx = x + steps[s][0], ny = y + steps[s][1];
                if (nx < 0 || ny < 0 || nx >= size || ny >= size || texels[ny * size + nx].filled)
                    continue;
                texels[ny * size + nx] = texels[edge[i]];
                next[found++] = ny * size + nx;
            }
        }
        int *swap = edge;
        edge = next;
        next = swap;
        count = found;
    }
    free(next);
    free(edge);
}

static uint8_t to_byte(float value) { return (uint8_t)(255 * g3d_clamp(value, 0, 1) + 0.5f); }

static void write_texels(const texel *texels, size_t total, g3d_image *out[G3D_SET_COUNT])
{
    for (size_t i = 0; i < total; i++) {
        const texel *t = &texels[i];
        uint8_t *color = out[G3D_SET_COLOR]->pixels + 4 * i, *normal = out[G3D_SET_NORMAL]->pixels + 4 * i;
        uint8_t *surface = out[G3D_SET_SURFACE]->pixels + 4 * i;
        for (int c = 0; c < 3; c++) {
            color[c] = to_byte(g3d_to_srgb(g3d_clamp(t->color[c], 0, 1)));
            normal[c] = to_byte(g3d_axis(t->normal, c) * 0.5f + 0.5f);
        }
        surface[0] = to_byte(t->occlusion);
        surface[1] = to_byte(larger(t->roughness, 0.05f));
        surface[2] = to_byte(t->metallic);
    }
}

void g3d_bake(const g3d_scene *scene, const g3d_model *low, const g3d_model *high, const g3d_bake_options *options,
              const char *name, g3d_image *out[G3D_SET_COUNT], float *missed)
{
    int size = options->size;
    size_t total = (size_t)size * (size_t)size;
    baker k = { .scene = scene, .high = high, .options = options, .tree = tree_new(high, NULL), .fan = fan_new(options->samples) };
    g3d_bounds bounds = g3d_model_bounds(low);
    k.grain = fmaxf(0.04f * g3d_length(g3d_sub(bounds.max, bounds.min)), 1e-5f);
    for (int i = 0; i < 3; i++) {
        k.wear[i] = g3d_to_linear((float)(options->wear_color >> (16 - 8 * i) & 255) / 255);
        k.dirt[i] = g3d_to_linear((float)(options->dirt_color >> (16 - 8 * i) & 255) / 255);
    }
    texel *texels = g3d_alloc(total, sizeof *texels);
    for (int p = 0; p < low->part_count; p++)
        for (int t = 0; t < low->parts[p].index_count; t += 3)
            bake_triangle(&k, &low->parts[p], low->parts[p].indices + t, texels, size, 0);
    /* Slivers may lie between the middles of all texels, and filtering reads a
       little past every border. */
    int points = k.points, misses = k.misses;
    for (int p = 0; p < low->part_count; p++)
        for (int t = 0; t < low->parts[p].index_count; t += 3)
            bake_triangle(&k, &low->parts[p], low->parts[p].indices + t, texels, size, 0.75f);
    k.points = points;
    k.misses = misses;
    *missed = k.points ? (float)k.misses / (float)k.points : 0;
    spread_borders(texels, size);
    g3d_image_set(name, size, out);
    write_texels(texels, total, out);
    free(texels);
    tree_free(&k.tree);
}

/* ---- Far-away pictures ---- */

typedef struct { float color[3], alpha, occlusion, roughness, metallic; g3d_vec3 normal; } seen;

/* What a ray meets, looking through the empty parts of leaves and mixing in
   see-through layers. */
static seen look(const ray_tree *tree, const g3d_scene *scene, const g3d_model *model, g3d_vec3 origin,
                 g3d_vec3 direction, float limit)
{
    seen out = { { 0, 0, 0 }, 0, 0, 0, 0, { 0, 0, 0 } };
    float step = limit * 1e-5f;
    ray_hit hit;
    for (int layer = 0; layer < 256 && out.alpha < 0.99f && cast(tree, origin, direction, limit, HIT_ANY, &hit); layer++) {
        const g3d_part *part = &model->parts[hit.triangle->part];
        const g3d_material *material = part->material >= 0 ? &scene->materials[part->material] : NULL;
        const unsigned *index = part->indices + 3 * hit.triangle->triangle;
        const float w[3] = { 1 - hit.u - hit.v, hit.u, hit.v };
        origin = g3d_add(origin, g3d_mul(direction, hit.distance + step));
        limit -= hit.distance + step;
        if (hit.back && !(material && material->double_sided))
            continue;
        g3d_vec2 uv = { 0, 0 };
        float shade = 0;
        for (int i = 0; i < 3; i++) {
            const g3d_vertex *v = &part->vertices[index[i]];
            uv = g3d_v2(uv.x + v->uv.x * w[i], uv.y + v->uv.y * w[i]);
            shade += v->shade * w[i];
        }
        g3d_sample s;
        g3d_sample_material(scene, part->material, uv, &s);
        if (material && material->alpha == G3D_MASK && s.alpha < material->alpha_cutoff)
            continue;
        float cover = (material && material->alpha == G3D_BLEND ? g3d_clamp(s.alpha, 0, 1) : 1) * (1 - out.alpha);
        g3d_vec3 normal = g3d_sample_normal(scene, part, index, w, uv, true);
        for (int i = 0; i < 3; i++)
            out.color[i] += cover * (s.color[i] * shade + s.emissive[i]);
        out.occlusion += cover * s.occlusion;
        out.roughness += cover * s.roughness;
        out.metallic += cover * s.metallic;
        out.normal = g3d_add(out.normal, g3d_mul(normal, cover * (hit.back ? -1.0f : 1.0f)));
        out.alpha += cover;
    }
    return out;
}

g3d_model g3d_far_picture(g3d_scene *scene, const g3d_model *model, const char *name, int size)
{
    enum { ACROSS = 3, MARGIN = 2 };
    int cell = size / 2;
    size_t total = (size_t)size * (size_t)size;
    ray_tree tree = tree_new(model, NULL);
    g3d_bounds bounds = g3d_model_bounds(model);
    g3d_vec3 extent = g3d_sub(bounds.max, bounds.min), center = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f);
    float reach = g3d_length(extent) + 1e-6f;
    texel *texels = g3d_alloc(total, sizeof *texels);
    float *alpha = g3d_alloc(total, sizeof *alpha);
    g3d_mesh quads = g3d_mesh_new();
    quads.uv_method = G3D_UV_IMPORTED;
    for (int side = 0; side < 4; side++) { /* front, right, back, left */
        static const float ways[4][2] = { { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 } };
        g3d_vec3 facing = g3d_v3(ways[side][0], 0, ways[side][1]), right = g3d_cross(g3d_v3(0, 1, 0), facing);
        float width = fmaxf(side & 1 ? extent.z : extent.x, 1e-6f), height = fmaxf(extent.y, 1e-6f);
        int left = side % 2 * cell, top = side / 2 * cell, inner = cell - 2 * MARGIN;
        for (int y = 0; y < cell; y++)
            for (int x = 0; x < cell; x++) {
                size_t at = (size_t)(top + y) * (size_t)size + (size_t)(left + x);
                texel *t = &texels[at];
                g3d_vec3 normal = { 0, 0, 0 };
                float cover = 0;
                for (int j = 0; j < ACROSS * ACROSS; j++) {
                    float u = ((float)(x - MARGIN) + ((float)(j % ACROSS) + 0.5f) / ACROSS) / (float)inner - 0.5f;
                    float v = 0.5f - ((float)(y - MARGIN) + ((float)(j / ACROSS) + 0.5f) / ACROSS) / (float)inner;
                    g3d_vec3 from = g3d_add(g3d_add(center, g3d_mul(facing, reach)), g3d_mul(right, u * width));
                    from.y += v * height;
                    seen s = look(&tree, scene, model, from, g3d_mul(facing, -1), 2 * reach);
                    for (int i = 0; i < 3; i++)
                        t->color[i] += s.color[i];
                    t->occlusion += s.occlusion;
                    t->roughness += s.roughness;
                    t->metallic += s.metallic;
                    normal = g3d_add(normal, s.normal);
                    cover += s.alpha;
                }
                if (cover <= 0)
                    continue;
                for (int i = 0; i < 3; i++)
                    t->color[i] /= cover;
                t->occlusion /= cover;
                t->roughness /= cover;
                t->metallic /= cover;
                t->normal = g3d_normalize(g3d_v3(g3d_dot(normal, right), normal.y, fmaxf(g3d_dot(normal, facing), 0.4f * cover)));
                t->filled = true;
                alpha[at] = cover / (ACROSS * ACROSS);
            }
        int ids[4];
        float u0 = ((float)left + MARGIN) / (float)size, v0 = ((float)top + MARGIN) / (float)size;
        float span = (float)inner / (float)size;
        for (int k = 0; k < 4; k++) {
            g3d_vec3 p = g3d_add(center, g3d_mul(right, (k == 1 || k == 2 ? 0.5f : -0.5f) * width));
            p.y += (k >= 2 ? 0.5f : -0.5f) * height;
            ids[k] = g3d_mesh_vertex(&quads, p);
        }
        int f = g3d_mesh_face(&quads, ids, 4, NULL);
        for (int k = 0; k < 4; k++)
            quads.corners[quads.faces[f].first + k].uv = g3d_v2(u0 + (k == 1 || k == 2 ? span : 0), v0 + (k >= 2 ? 0 : span));
    }
    tree_free(&tree);
    spread_borders(texels, size);
    g3d_image *images[G3D_SET_COUNT];
    g3d_image_set(name, size, images);
    write_texels(texels, total, images);
    for (size_t i = 0; i < total; i++)
        images[G3D_SET_COLOR]->pixels[4 * i + 3] = to_byte(alpha[i]);
    free(alpha);
    free(texels);

    g3d_material material = g3d_material_default(name);
    material.metallic = material.roughness = 1;
    material.maps[G3D_MAP_COLOR] = g3d_scene_add_image(scene, images[G3D_SET_COLOR]);
    material.maps[G3D_MAP_NORMAL] = g3d_scene_add_image(scene, images[G3D_SET_NORMAL]);
    material.maps[G3D_MAP_SURFACE] = material.maps[G3D_MAP_OCCLUSION] = g3d_scene_add_image(scene, images[G3D_SET_SURFACE]);
    material.alpha = G3D_MASK;
    material.alpha_cutoff = 0.4f;
    int slot = g3d_scene_add_material(scene, material);
    for (int f = 0; f < quads.face_count; f++) {
        quads.faces[f].material = slot;
        quads.faces[f].card = G3D_CARD_FLAT;
    }
    quads.uv_valid = true;
    /* Build it alone, without the scene's shadows, which are in the picture. */
    g3d_scene alone = *scene;
    g3d_object object = { "far", quads, -1, 0 };
    alone.objects = &object;
    alone.object_count = 1;
    alone.shadow = 0;
    g3d_model out = g3d_model_new(&alone, NULL);
    g3d_mesh_free(&object.mesh);
    g3d_model_optimize(&out);
    return out;
}
