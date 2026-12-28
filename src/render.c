#include "render.h"

#include "surface.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

#define SAMPLES 2 /* per pixel, each way */

typedef struct {
    g3d_vec3 right, up, back, eye;
    float focal, near;
    int size;
    float *depth;
    float *color; /* linear RGB */
} canvas;

typedef struct { float x, y, w; } screen_point; /* w is 1 / distance */

static screen_point to_screen(const canvas *c, g3d_vec3 p)
{
    g3d_vec3 d = g3d_sub(p, c->eye);
    float distance = -g3d_dot(d, c->back), half = (float)c->size / 2;
    screen_point s = { 0, 0, -1 };
    if (distance <= c->near)
        return s;
    s.w = 1 / distance;
    s.x = half + g3d_dot(d, c->right) * c->focal * s.w * half;
    s.y = half - g3d_dot(d, c->up) * c->focal * s.w * half;
    return s;
}

static g3d_vec3 light(const g3d_sample *s, g3d_vec3 view, g3d_vec3 direction, float strength)
{
    g3d_vec3 n = s->normal, half = g3d_normalize(g3d_add(view, direction));
    float nl = g3d_dot(n, direction), nv = fmaxf(g3d_dot(n, view), 0.05f), nh = fmaxf(g3d_dot(n, half), 0);
    if (nl <= 0)
        return g3d_v3(0, 0, 0);
    float a = fmaxf(s->roughness * s->roughness, 0.02f), a2 = a * a, d = nh * nh * (a2 - 1) + 1, k = a / 2;
    float specular = a2 / (4 * d * d * (nl * (1 - k) + k) * (nv * (1 - k) + k));
    float fresnel = powf(1 - fmaxf(g3d_dot(half, view), 0), 5), out[3];
    for (int i = 0; i < 3; i++) {
        float base = 0.04f + (s->color[i] - 0.04f) * s->metallic, f = base + (1 - base) * fresnel;
        out[i] = ((1 - f) * (1 - s->metallic) * s->color[i] + f * fminf(specular, 40)) * nl * strength;
    }
    return g3d_v3(out[0], out[1], out[2]);
}

/* A simple studio: bright above, dim below, with a soft window in front. */
static float surroundings(const canvas *c, g3d_vec3 direction, float roughness)
{
    float up = g3d_dot(direction, g3d_v3(0, 1, 0));
    float sky = 0.35f + 0.55f * g3d_clamp(up * (1.6f - roughness) + 0.35f, 0, 1);
    float window = g3d_dot(direction, g3d_normalize(g3d_add(c->back, g3d_v3(0, 0.8f, 0))));
    return sky + (1 - roughness) * 1.2f * g3d_clamp((window - 0.75f) * 6, 0, 1);
}

static g3d_vec3 shade(const canvas *c, const g3d_sample *s, g3d_vec3 view)
{
    g3d_vec3 key = g3d_normalize(g3d_add(g3d_add(c->back, g3d_mul(c->right, -0.8f)), g3d_v3(0, 1.1f, 0)));
    g3d_vec3 rim = g3d_normalize(g3d_add(g3d_mul(c->right, 1.0f), g3d_v3(0, 0.3f, 0)));
    g3d_vec3 sum = g3d_add(light(s, view, key, 2.0f), light(s, view, rim, 0.5f));
    g3d_vec3 n = s->normal, mirror = g3d_sub(g3d_mul(n, 2 * g3d_dot(n, view)), view);
    float ambient = (0.3f + 0.25f * n.y) * s->occlusion, reflected = surroundings(c, mirror, s->roughness) * s->occlusion;
    float edge = powf(1 - fmaxf(g3d_dot(n, view), 0), 5) * (1 - s->roughness), out[3];
    for (int i = 0; i < 3; i++) {
        float base = 0.04f + (s->color[i] - 0.04f) * s->metallic, f = base + (1 - base) * edge;
        out[i] = (1 - f) * (1 - s->metallic) * s->color[i] * ambient + f * reflected + s->emissive[i];
    }
    return g3d_add(sum, g3d_v3(out[0], out[1], out[2]));
}

static void draw_triangle(canvas *c, const g3d_part *part, int triangle, const g3d_scene *scene, g3d_render_mode mode,
                          bool blend)
{
    const g3d_material *material = part->material >= 0 ? &scene->materials[part->material] : NULL;
    const unsigned *index = part->indices + 3 * triangle;
    const g3d_vertex *v[3] = { &part->vertices[index[0]], &part->vertices[index[1]], &part->vertices[index[2]] };
    int flags = part->flags ? part->flags[triangle] : 7;
    screen_point p[3];
    for (int i = 0; i < 3; i++) {
        p[i] = to_screen(c, v[i]->position);
        if (p[i].w <= 0)
            return;
    }
    float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[1].y - p[0].y) * (p[2].x - p[0].x);
    bool front = area < 0; /* screen Y points down */
    if (fabsf(area) < 1e-9f || (!front && !(material && material->double_sided)))
        return;
    float side_length[3];
    for (int i = 0; i < 3; i++)
        side_length[i] = hypotf(p[(i + 1) % 3].x - p[i].x, p[(i + 1) % 3].y - p[i].y);

    float density = 0; /* texture pixels per metre */
    if (mode == G3D_DENSITY) {
        g3d_vec2 e = g3d_v2(v[1]->uv.x - v[0]->uv.x, v[1]->uv.y - v[0]->uv.y);
        g3d_vec2 f = g3d_v2(v[2]->uv.x - v[0]->uv.x, v[2]->uv.y - v[0]->uv.y);
        float surface = g3d_length(g3d_cross(g3d_sub(v[1]->position, v[0]->position), g3d_sub(v[2]->position, v[0]->position)));
        if (surface > 0)
            density = (float)g3d_material_size(scene, part->material) * sqrtf(fabsf(e.x * f.y - e.y * f.x) / surface);
    }
    int x0 = (int)fmaxf(floorf(fminf(p[0].x, fminf(p[1].x, p[2].x))), 0);
    int y0 = (int)fmaxf(floorf(fminf(p[0].y, fminf(p[1].y, p[2].y))), 0);
    int x1 = (int)fminf(ceilf(fmaxf(p[0].x, fmaxf(p[1].x, p[2].x))), (float)c->size);
    int y1 = (int)fminf(ceilf(fmaxf(p[0].y, fmaxf(p[1].y, p[2].y))), (float)c->size);
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f, b[3];
            for (int i = 0; i < 3; i++) {
                const screen_point *s = &p[(i + 1) % 3], *e = &p[(i + 2) % 3];
                b[i] = ((e->x - s->x) * (py - s->y) - (e->y - s->y) * (px - s->x)) / area;
            }
            if (b[0] < 0 || b[1] < 0 || b[2] < 0)
                continue;
            float w = b[0] * p[0].w + b[1] * p[1].w + b[2] * p[2].w;
            size_t at = (size_t)y * (size_t)c->size + (size_t)x;
            if (w <= c->depth[at])
                continue;
            float line = FLT_MAX;
            for (int i = 0; i < 3; i++)
                if (flags & (1 << i))
                    line = fminf(line, b[(i + 2) % 3] * fabsf(area) / side_length[i]);
            for (int i = 0; i < 3; i++)
                b[i] *= p[i].w / w;
            g3d_vec3 position = { 0, 0, 0 };
            g3d_vec2 uv = { 0, 0 };
            float shadow = 0;
            for (int i = 0; i < 3; i++) {
                position = g3d_add(position, g3d_mul(v[i]->position, b[i]));
                uv = g3d_v2(uv.x + v[i]->uv.x * b[i], uv.y + v[i]->uv.y * b[i]);
                shadow += v[i]->shade * b[i];
            }
            g3d_sample s;
            g3d_sample_material(scene, mode == G3D_SHADED ? part->material : -1, uv, &s);
            if (mode == G3D_SHADED && material && material->alpha == G3D_MASK && s.alpha < material->alpha_cutoff)
                continue;
            s.normal = g3d_mul(g3d_sample_normal(scene, part, index, b, uv, mode == G3D_SHADED), front ? 1.0f : -1.0f);
            for (int i = 0; i < 3 && mode == G3D_SHADED; i++)
                s.color[i] *= shadow;
            if (mode == G3D_UV_CHECKER) {
                int cell = ((int)floorf(uv.x * 16) + (int)floorf(uv.y * 16)) & 1;
                float fu = uv.x - floorf(uv.x), fv = uv.y - floorf(uv.y);
                s.color[0] = (0.15f + 0.75f * fu) * (cell ? 1 : 0.45f);
                s.color[1] = (0.15f + 0.75f * fv) * (cell ? 1 : 0.45f);
                s.color[2] = 0.35f * (cell ? 1 : 0.45f);
            }
            if (mode == G3D_DENSITY) {
                /* Blue to green to red, one step per doubling around 512. */
                float level = density > 0 ? g3d_clamp(log2f(density / 512), -1.5f, 1.5f) / 1.5f : 0;
                s.color[0] = density > 0 ? 0.05f + 0.8f * fmaxf(level, 0) : 0.4f;
                s.color[1] = density > 0 ? 0.05f + 0.7f * (1 - fabsf(level)) : 0.4f;
                s.color[2] = density > 0 ? 0.05f + 0.8f * fmaxf(-level, 0) : 0.4f;
            }
            for (int i = 0; i < 12 && mode == G3D_WEIGHTS; i++) {
                /* A colour per joint, mixed the way the joints are. */
                const g3d_skin *skin = &v[i / 4]->skin;
                float hue = (float)skin->joint[i % 4] * 0.61803399f;
                float share = b[i / 4] * (float)skin->weight[i % 4] / 255;
                for (int k = 0; k < 3; k++)
                    s.color[k] = (i ? s.color[k] : 0) + share * (0.02f + 0.7f * g3d_clamp(fabsf(6 * (hue + (float)k / 3 - floorf(hue + (float)k / 3)) - 3) - 1, 0, 1));
            }
            g3d_vec3 color;
            if (mode == G3D_NORMALS) {
                color = g3d_mul(g3d_add(s.normal, g3d_v3(1, 1, 1)), 0.5f);
                color = g3d_v3(g3d_to_linear(color.x), g3d_to_linear(color.y), g3d_to_linear(color.z));
            } else {
                if (mode == G3D_WIREFRAME && flags & G3D_TRI_SELECTED)
                    s.color[0] = 0.9f, s.color[1] = 0.25f, s.color[2] = 0.03f;
                color = shade(c, &s, g3d_normalize(g3d_sub(c->eye, position)));
            }
            if (mode == G3D_WIREFRAME)
                color = g3d_mul(color, 0.08f + 0.92f * g3d_clamp(line / SAMPLES - 0.4f, 0, 1));
            float cover = blend ? g3d_clamp(s.alpha, 0, 1) : 1, *out = c->color + 3 * at;
            out[0] += (color.x - out[0]) * cover;
            out[1] += (color.y - out[1]) * cover;
            out[2] += (color.z - out[2]) * cover;
            if (!blend)
                c->depth[at] = w;
        }
}

static void draw_line(canvas *c, g3d_vec3 from, g3d_vec3 to, const float *color)
{
    screen_point a = to_screen(c, from), b = to_screen(c, to);
    if (a.w <= 0 || b.w <= 0)
        return;
    int steps = (int)fminf(hypotf(b.x - a.x, b.y - a.y) + 1, 20000);
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps;
        int x = (int)(a.x + (b.x - a.x) * t), y = (int)(a.y + (b.y - a.y) * t);
        for (int k = 0; k < SAMPLES * SAMPLES; k++) {
            int px = x + k % SAMPLES, py = y + k / SAMPLES;
            if (px < 0 || py < 0 || px >= c->size || py >= c->size)
                continue;
            float *out = c->color + 3 * ((size_t)py * (size_t)c->size + (size_t)px);
            memcpy(out, color, 3 * sizeof *out);
        }
    }
}

static void draw_outline(canvas *c, const g3d_mesh *mesh, const float *color)
{
    for (int f = 0; f < mesh->face_count; f++) {
        const g3d_corner *corners = mesh->corners + mesh->faces[f].first;
        for (int i = 0; i < mesh->faces[f].count; i++)
            draw_line(c, mesh->verts[corners[i].vertex], mesh->verts[corners[(i + 1) % mesh->faces[f].count].vertex], color);
    }
}

typedef struct { float distance; int part, triangle; } blended;

static int far_first(const void *a, const void *b)
{
    float x = ((const blended *)a)->distance, y = ((const blended *)b)->distance;
    return x > y ? -1 : x < y;
}

void g3d_view_fit(g3d_view *view, const g3d_model *models, int count)
{
    g3d_bounds bounds = g3d_bounds_empty();
    for (int m = 0; m < count; m++) {
        g3d_bounds own = g3d_model_bounds(&models[m]);
        g3d_bounds_add(&bounds, own.min);
        g3d_bounds_add(&bounds, own.max);
    }
    for (int i = 0; view->overlay && i < view->overlay->vert_count; i++)
        g3d_bounds_add(&bounds, view->overlay->verts[i]);
    view->center = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f);
    view->radius = 1e-4f;
    for (int m = 0; m < count; m++)
        for (int i = 0; i < models[m].part_count; i++)
            for (int v = 0; v < models[m].parts[i].vertex_count; v++) {
                float away = g3d_length(g3d_sub(models[m].parts[i].vertices[v].position, view->center));
                view->radius = fmaxf(view->radius, away);
            }
}

void g3d_render(const g3d_model *model, const g3d_scene *scene, const g3d_view *view, uint8_t *image, int stride)
{
    canvas c = { 0 };
    c.size = view->size * SAMPLES;
    size_t pixels = (size_t)c.size * (size_t)c.size;
    c.depth = g3d_alloc(pixels, sizeof *c.depth);
    c.color = g3d_alloc(pixels, 3 * sizeof *c.color);
    for (size_t i = 0; i < pixels; i++) {
        float t = (float)(i / (size_t)c.size) / (float)c.size;
        c.color[3 * i] = c.color[3 * i + 1] = 0.55f - 0.25f * t;
        c.color[3 * i + 2] = 0.58f - 0.25f * t;
    }

    g3d_view fitted = *view;
    if (view->radius <= 0)
        g3d_view_fit(&fitted, model, 1);
    g3d_vec3 center = fitted.center;
    float radius = fitted.radius;
    float azimuth = g3d_radians(view->azimuth), elevation = g3d_radians(g3d_clamp(view->elevation, -90, 90));
    c.back = g3d_v3(sinf(azimuth) * cosf(elevation), sinf(elevation), cosf(azimuth) * cosf(elevation));
    c.right = g3d_v3(cosf(azimuth), 0, -sinf(azimuth));
    c.up = g3d_cross(c.back, c.right);
    float half_view = g3d_radians(15);
    c.focal = view->zoom / tanf(half_view);
    float distance = radius / sinf(half_view) * 1.02f;
    c.eye = g3d_add(center, g3d_mul(c.back, distance));
    c.near = distance * 0.01f;

    int blend_count = 0;
    blended *list = g3d_alloc((size_t)g3d_model_triangles(model), sizeof *list);
    for (int i = 0; i < model->part_count; i++) {
        const g3d_part *part = &model->parts[i];
        bool blend = view->mode == G3D_SHADED && part->material >= 0 && scene->materials[part->material].alpha == G3D_BLEND;
        for (int t = 0; t < part->index_count / 3; t++) {
            if (!blend) {
                draw_triangle(&c, part, t, scene, view->mode, false);
                continue;
            }
            g3d_vec3 d = g3d_sub(part->vertices[part->indices[3 * t]].position, c.eye);
            blended item = { g3d_length(d), i, t };
            list[blend_count++] = item;
        }
    }
    qsort(list, (size_t)blend_count, sizeof *list, far_first);
    for (int i = 0; i < blend_count; i++)
        draw_triangle(&c, &model->parts[list[i].part], list[i].triangle, scene, view->mode, true);
    free(list);
    static const float green[3] = { 0.02f, 0.6f, 0.1f }, orange[3] = { 1, 0.25f, 0.01f };
    if (view->overlay)
        draw_outline(&c, view->overlay, green);
    if (view->bones)
        draw_outline(&c, view->bones, orange);

    for (int y = 0; y < view->size; y++)
        for (int x = 0; x < view->size * 3; x++) {
            float sum = 0;
            for (int j = 0; j < SAMPLES; j++)
                for (int i = 0; i < SAMPLES; i++)
                    sum += g3d_to_srgb(g3d_clamp(c.color[3 * ((size_t)(y * SAMPLES + j) * (size_t)c.size +
                                                              (size_t)(x / 3 * SAMPLES + i)) + (size_t)(x % 3)], 0, 1));
            image[(size_t)y * (size_t)stride + (size_t)x] = (uint8_t)(255 * sum / (SAMPLES * SAMPLES) + 0.5f);
        }
    free(c.color);
    free(c.depth);
}
