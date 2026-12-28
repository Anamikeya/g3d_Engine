#include "surface.h"

#include <string.h>

/* RGBA in 0-1, blended between the four nearest pixels, repeating. */
static void sample_image(const g3d_image *image, g3d_vec2 uv, float out[4])
{
    float x = (uv.x - floorf(uv.x)) * (float)image->width - 0.5f, y = (uv.y - floorf(uv.y)) * (float)image->height - 0.5f;
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - (float)ix, fy = y - (float)iy;
    memset(out, 0, 4 * sizeof *out);
    for (int i = 0; i < 4; i++) {
        int px = (ix + (i & 1) + image->width) % image->width, py = (iy + (i >> 1) + image->height) % image->height;
        float weight = (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy) / 255.0f;
        const uint8_t *pixel = image->pixels + 4 * ((size_t)py * (size_t)image->width + (size_t)px);
        for (int k = 0; k < 4; k++)
            out[k] += weight * pixel[k];
    }
}

void g3d_sample_material(const g3d_scene *scene, int index, g3d_vec2 uv, g3d_sample *s)
{
    g3d_material plain = g3d_material_default("");
    const g3d_material *m = index >= 0 ? &scene->materials[index] : &plain;
    float texel[4];
    if (index < 0)
        plain.color[0] = plain.color[1] = plain.color[2] = 0.5f;
    for (int i = 0; i < 3; i++) {
        s->color[i] = m->color[i];
        s->emissive[i] = m->emissive[i];
    }
    s->alpha = m->color[3];
    s->metallic = m->metallic;
    s->roughness = m->roughness;
    s->occlusion = 1;
    if (m->maps[G3D_MAP_COLOR] >= 0) {
        sample_image(scene->images[m->maps[G3D_MAP_COLOR]], uv, texel);
        for (int i = 0; i < 3; i++)
            s->color[i] *= g3d_to_linear(texel[i]);
        s->alpha *= texel[3];
    }
    if (m->maps[G3D_MAP_SURFACE] >= 0) {
        sample_image(scene->images[m->maps[G3D_MAP_SURFACE]], uv, texel);
        s->roughness *= texel[1];
        s->metallic *= texel[2];
    }
    if (m->maps[G3D_MAP_OCCLUSION] >= 0) {
        sample_image(scene->images[m->maps[G3D_MAP_OCCLUSION]], uv, texel);
        s->occlusion = texel[0];
    }
    if (m->maps[G3D_MAP_EMISSIVE] >= 0) {
        sample_image(scene->images[m->maps[G3D_MAP_EMISSIVE]], uv, texel);
        for (int i = 0; i < 3; i++)
            s->emissive[i] *= g3d_to_linear(texel[i]);
    }
}

g3d_vec3 g3d_sample_normal(const g3d_scene *scene, const g3d_part *part, const unsigned index[3], const float weights[3],
                           g3d_vec2 uv, bool detail)
{
    g3d_vec3 n = { 0, 0, 0 }, t = { 0, 0, 0 };
    float side = 0, texel[4];
    for (int i = 0; i < 3; i++) {
        const g3d_vertex *v = &part->vertices[index[i]];
        n = g3d_add(n, g3d_mul(v->normal, weights[i]));
        t = g3d_add(t, g3d_mul(g3d_v3(v->tangent[0], v->tangent[1], v->tangent[2]), weights[i]));
        side += v->tangent[3];
    }
    int map = detail && part->material >= 0 ? scene->materials[part->material].maps[G3D_MAP_NORMAL] : -1;
    if (map < 0 || side == 0)
        return g3d_normalize(n);
    g3d_vec3 b = g3d_mul(g3d_cross(n, t), side < 0 ? -1.0f : 1.0f);
    sample_image(scene->images[map], uv, texel);
    g3d_vec3 sum = g3d_add(g3d_mul(t, texel[0] * 2 - 1), g3d_mul(b, texel[1] * 2 - 1));
    return g3d_normalize(g3d_add(sum, g3d_mul(n, texel[2] * 2 - 1)));
}
