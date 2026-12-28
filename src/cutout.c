#include "cutout.h"

#include <stdlib.h>
#include <string.h>

typedef struct { float color[3], nx, ny, light, cover; int mark; } dot;

/* One drawing, larger than its cell so that edges come out smooth. X goes
   right and Y up, both from 0 to 1. */
typedef struct {
    dot *dots;
    int size;
    float color[3], color2[3];
    uint32_t random;
    int strokes;
} drawing;

static float random_unit(drawing *d)
{
    d->random = g3d_hash(d->random + 0x9e3779b9U);
    return (float)(d->random >> 8) / 16777216.0f;
}

static float between(drawing *d, float low, float high) { return low + (high - low) * random_unit(d); }

static g3d_vec2 toward(g3d_vec2 from, float degrees, float length)
{
    return g3d_v2(from.x + sinf(g3d_radians(degrees)) * length, from.y + cosf(g3d_radians(degrees)) * length);
}

typedef enum { LEAF, BLADE, NEEDLE, STEM, CRACK } stroke_kind;

static float stroke_width(stroke_kind kind, float s)
{
    switch (kind) {
    case LEAF: return sinf(G3D_PI * powf(s, 0.75f)) * (1 - 0.25f * s);
    case BLADE: return powf(1 - s, 0.6f);
    case NEEDLE: return 1 - 0.6f * s;
    case CRACK: return 1 - 0.85f * s;
    default: return 1 - 0.5f * s;
    }
}

static dot *dot_at(drawing *d, float x, float y)
{
    int px = (int)floorf(x * (float)d->size), py = (int)floorf(y * (float)d->size);
    int margin = d->size / 64;
    if (px < margin || py < margin || px >= d->size - margin || py >= d->size - margin)
        return NULL;
    return &d->dots[(size_t)py * (size_t)d->size + (size_t)px];
}

/* Draws along a curve that bends towards `middle`. `tone` mixes the two
   colours; `half` is half the width. */
static void stroke(drawing *d, stroke_kind kind, g3d_vec2 from, g3d_vec2 middle, g3d_vec2 to, float half, float tone)
{
    float length = hypotf(middle.x - from.x, middle.y - from.y) + hypotf(to.x - middle.x, to.y - middle.y);
    int steps = (int)(length * (float)d->size * 1.5f) + 2, id = ++d->strokes;
    float pixel = 1 / (float)d->size;
    for (int pass = kind == LEAF ? 0 : 1; pass < 2; pass++) /* first the shade it casts on what is below */
        for (int i = 0; i <= steps; i++) {
            float s = (float)i / (float)steps, a = (1 - s) * (1 - s), b = 2 * s * (1 - s), c = s * s;
            float x = a * from.x + b * middle.x + c * to.x, y = a * from.y + b * middle.y + c * to.y;
            float tx = (1 - s) * (middle.x - from.x) + s * (to.x - middle.x);
            float ty = (1 - s) * (middle.y - from.y) + s * (to.y - middle.y), tl = hypotf(tx, ty) + 1e-9f;
            tx /= tl, ty /= tl;
            float width = half * stroke_width(kind, s), reach = pass ? width : width + 0.012f;
            for (float off = -reach; off <= reach; off += 0.6f * pixel) {
                dot *at = dot_at(d, x + ty * off, y - tx * off);
                if (!at)
                    continue;
                if (!pass) {
                    if (at->cover > 0 && at->mark != id)
                        at->light *= 0.72f;
                    at->mark = id;
                    continue;
                }
                float across = half > 0 ? off / half : 0, mix = tone, side = 0, light = 1;
                if (kind == LEAF) {
                    /* A pale rib in the middle, side veins, and two halves that fold up. */
                    float vein = fabsf(sinf((s * 7 - fabsf(across) * 1.4f) * G3D_PI));
                    mix += 0.25f * (s - 0.5f) + 0.18f * (1 - vein) * (vein < 0.35f);
                    mix += fabsf(across) < 0.07f ? 0.3f : 0;
                    side = across < 0 ? -0.35f : 0.35f;
                    light = 0.88f + 0.12f * vein;
                } else if (kind == BLADE) {
                    mix += 0.45f * s;
                    light = 0.45f + 0.55f * g3d_clamp(s * 2.5f, 0, 1);
                    side = 0.5f * across;
                } else if (kind == CRACK) {
                    light = 0.55f + 0.45f * fabsf(across);
                    side = -0.7f * across;
                } else {
                    side = 0.6f * across;
                }
                mix = g3d_clamp(mix, 0, 1);
                for (int k = 0; k < 3; k++)
                    at->color[k] = d->color[k] + (d->color2[k] - d->color[k]) * mix;
                float along = kind == LEAF ? 0.5f * (s - 0.35f) : 0;
                at->nx = ty * side + tx * along;
                at->ny = -tx * side + ty * along;
                at->light = light;
                at->cover = 1;
            }
        }
}

/* The point part of the way along the same kind of curve. */
static g3d_vec2 on_curve(g3d_vec2 from, g3d_vec2 middle, g3d_vec2 to, float s)
{
    float a = (1 - s) * (1 - s), b = 2 * s * (1 - s), c = s * s;
    return g3d_v2(a * from.x + b * middle.x + c * to.x, a * from.y + b * middle.y + c * to.y);
}

static void draw_leaf(drawing *d, g3d_vec2 at, float degrees, float length)
{
    g3d_vec2 end = toward(at, degrees + between(d, -14, 14), length), middle = toward(at, degrees, length * 0.5f);
    stroke(d, LEAF, at, middle, end, length * between(d, 0.24f, 0.3f), between(d, 0.05f, 0.65f));
}

static void draw_leaves(drawing *d)
{
    g3d_vec2 root = { 0.5f, 0.02f };
    static const float lean[5] = { -46, 46, -24, 24, 0 };
    for (int i = 0; i < 5; i++) {
        float angle = lean[i] + between(d, -7, 7), length = (i == 4 ? 0.74f : i > 1 ? 0.62f : 0.44f) * between(d, 0.92f, 1.05f);
        g3d_vec2 middle = toward(root, angle * 0.7f, length * 0.5f), end = toward(root, angle, length);
        stroke(d, STEM, root, middle, end, 0.007f, 0.1f);
        int pairs = i > 1 ? 5 : 4;
        for (int k = 0; k < pairs * 2; k++) {
            float s = 0.25f + 0.7f * (float)k / (float)(pairs * 2 - 1);
            float turn = (k & 1 ? 1.0f : -1.0f) * between(d, 38, 68);
            draw_leaf(d, on_curve(root, middle, end, s), angle + turn, between(d, 0.15f, 0.2f) * (1.1f - 0.25f * s));
        }
        draw_leaf(d, end, angle, 0.17f);
    }
}

static void draw_twig(drawing *d, g3d_vec2 from, float degrees, float length)
{
    g3d_vec2 middle = toward(from, degrees - 4, length * 0.5f), end = toward(from, degrees, length);
    int count = (int)(length * 110);
    float thin = fmaxf(0.0055f, 2.0f / (float)d->size);
    for (int k = 0; k < count * 2; k++) {
        float s = (float)k / (float)(count * 2), side = k & 1 ? 1.0f : -1.0f;
        g3d_vec2 at = on_curve(from, middle, end, s);
        float angle = degrees + side * between(d, 35, 60), size = between(d, 0.055f, 0.085f) * (1.1f - 0.5f * s);
        g3d_vec2 tip = toward(at, angle, size);
        stroke(d, NEEDLE, at, on_curve(at, at, tip, 0.7f), tip, thin, between(d, 0, 0.8f));
    }
    stroke(d, STEM, from, middle, end, 0.006f, 0);
}

static void draw_needles(drawing *d)
{
    g3d_vec2 root = { 0.5f, 0.02f }, middle = { 0.5f + between(d, -0.05f, 0.05f), 0.5f }, end = { 0.5f, 0.86f };
    stroke(d, STEM, root, middle, end, 0.011f, 0);
    for (int k = 0; k < 14; k++) {
        float s = 0.08f + 0.84f * (float)k / 13, side = k & 1 ? 1.0f : -1.0f;
        draw_twig(d, on_curve(root, middle, end, s), side * between(d, 48, 62), between(d, 0.42f, 0.5f) * (1.05f - 0.75f * s));
    }
    draw_twig(d, on_curve(root, middle, end, 0.5f), 0, 0.42f);
}

static void draw_grass(drawing *d)
{
    for (int k = 0; k < 26; k++) {
        /* Tall blades behind, short ones in front. */
        float height = 0.95f - 0.5f * (float)k / 25 * between(d, 0.7f, 1);
        g3d_vec2 from = { 0.5f + between(d, -0.3f, 0.3f), 0.0f };
        float lean = (from.x - 0.5f) * 55 + between(d, -14, 14);
        g3d_vec2 middle = toward(from, lean * 0.3f, height * 0.6f), to = toward(from, lean, height);
        stroke(d, BLADE, from, middle, to, between(d, 0.013f, 0.021f), between(d, 0, 0.45f));
    }
}

static void draw_crack(drawing *d, g3d_vec2 from, float degrees, float length, float half, int depth)
{
    int pieces = 5;
    for (int i = 0; i < pieces; i++) {
        degrees += between(d, -38, 38);
        g3d_vec2 to = toward(from, degrees, length / (float)pieces);
        float left = 1 - (float)i / (float)pieces;
        stroke(d, CRACK, from, on_curve(from, from, to, 0.7f), to, half * (0.25f + 0.75f * left), 0);
        if (depth && random_unit(d) < 0.55f)
            draw_crack(d, to, degrees + (random_unit(d) < 0.5f ? -1.0f : 1.0f) * between(d, 35, 70), length * 0.45f * left + 0.05f,
                       half * 0.6f * left, depth - 1);
        from = to;
    }
}

static float layers(float x, float y, float scale, int seed)
{
    return 0.6f * g3d_noise(g3d_v3(x * scale, y * scale, 0.5f), seed) +
           0.4f * g3d_noise(g3d_v3(x * scale * 2.7f, y * scale * 2.7f, 0.5f), seed + 1);
}

static bool in_arrow(float x, float y)
{
    if (y > 0.52f)
        return y < 0.92f && fabsf(x - 0.5f) < 0.36f * (0.92f - y) / 0.4f;
    return y > 0.08f && fabsf(x - 0.5f) < 0.13f;
}

/* Patterns that cover an area instead of following lines. */
static void draw_area(drawing *d, const g3d_cutout *o)
{
    for (int py = 0; py < d->size; py++)
        for (int px = 0; px < d->size; px++) {
            float x = ((float)px + 0.5f) / (float)d->size, y = ((float)py + 0.5f) / (float)d->size, mix = 0, cover;
            float grain = layers(x, y, 9, o->seed + 5);
            if (o->pattern == G3D_STAIN) {
                /* Thick at the top, running down in streaks. */
                float streak = 0.5f + 0.35f * g3d_noise(g3d_v3(x * 9, y * 1.2f, 0), o->seed) +
                               0.35f * g3d_noise(g3d_v3(x * 31, y * 2, 0), o->seed + 9);
                float edge = g3d_clamp(fminf(x, 1 - x) * 4, 0, 1) * g3d_clamp((1 - y) * 12, 0, 1);
                float down = g3d_clamp((y - 0.05f) * 1.5f + 0.75f * (streak - 0.5f), 0, 1);
                cover = 0.85f * edge * g3d_clamp(down * (0.7f + 0.7f * streak) + 0.35f * grain * down, 0, 1);
                mix = g3d_clamp(0.5f + grain, 0, 1);
            } else {
                bool inside = o->pattern == G3D_STRIPES || in_arrow(x, y);
                float chips = 0.5f + 0.5f * layers(x, y, 14, o->seed);
                float border = fminf(fminf(x, 1 - x), fminf(y, 1 - y)) * 8;
                bool painted = inside && border > 0.1f && chips + 0.1f * g3d_clamp(border, 0, 1) > 0.25f + 0.5f * o->wear;
                cover = painted ? 1.0f : 0.0f;
                if (o->pattern == G3D_STRIPES)
                    mix = (x + y) * 4 - floorf((x + y) * 4) < 0.5f ? 0.0f : 1.0f;
            }
            dot *at = &d->dots[(size_t)py * (size_t)d->size + (size_t)px];
            for (int k = 0; k < 3; k++)
                at->color[k] = d->color[k] + (d->color2[k] - d->color[k]) * mix;
            at->light = 1 + 0.12f * grain;
            at->cover = cover;
        }
}

int g3d_cutout_cells(g3d_cutout_pattern pattern) { return pattern <= G3D_GRASS ? 2 : 1; }

static uint8_t to_byte(float value) { return (uint8_t)(255 * g3d_clamp(value, 0, 1) + 0.5f); }

/* Copies colours outwards into the empty space, which shows up at the edges
   when a texture is filtered or shrunk. */
static void bleed(g3d_image *out[G3D_SET_COUNT], int size)
{
    size_t total = (size_t)size * (size_t)size;
    int *edge = g3d_alloc(total, sizeof *edge), *next = g3d_alloc(total, sizeof *next), count = 0;
    bool *filled = g3d_alloc(total, sizeof *filled);
    for (size_t i = 0; i < total; i++)
        if (out[G3D_SET_COLOR]->pixels[4 * i + 3]) {
            filled[i] = true;
            edge[count++] = (int)i;
        }
    while (count) {
        int found = 0;
        for (int i = 0; i < count; i++) {
            static const int steps[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
            for (int s = 0; s < 4; s++) {
                int x = edge[i] % size + steps[s][0], y = edge[i] / size + steps[s][1], to = y * size + x;
                if (x < 0 || y < 0 || x >= size || y >= size || filled[to])
                    continue;
                filled[to] = true;
                for (int k = 0; k < G3D_SET_COUNT; k++)
                    memcpy(out[k]->pixels + 4 * (size_t)to, out[k]->pixels + 4 * (size_t)edge[i], 3);
                next[found++] = to;
            }
        }
        int *swap = edge;
        edge = next;
        next = swap;
        count = found;
    }
    free(filled);
    free(next);
    free(edge);
}

void g3d_cutout_images(const char *name, const g3d_cutout *o, int size, g3d_image *out[G3D_SET_COUNT])
{
    int cells = g3d_cutout_cells(o->pattern), cell = size / cells, fine = cell > 512 ? 2 : 3;
    g3d_image_set(name, size, out);
    drawing d = { .size = cell * fine };
    size_t count = (size_t)d.size * (size_t)d.size;
    d.dots = g3d_alloc(count, sizeof *d.dots);
    for (int c = 0; c < cells * cells; c++) {
        memset(d.dots, 0, count * sizeof *d.dots);
        d.random = g3d_hash((uint32_t)(o->seed * 97 + c));
        d.strokes = 0;
        bool other = o->mixed && c / cells;
        uint32_t color = other ? o->other_color : o->color, color2 = other ? o->other_color2 : o->color2;
        for (int k = 0; k < 3; k++) {
            d.color[k] = (float)(color >> (16 - 8 * k) & 255) / 255;
            d.color2[k] = (float)(color2 >> (16 - 8 * k) & 255) / 255;
        }
        switch (other ? o->other : o->pattern) {
        case G3D_LEAVES: draw_leaves(&d); break;
        case G3D_NEEDLES: draw_needles(&d); break;
        case G3D_GRASS: draw_grass(&d); break;
        case G3D_CRACKS: {
            float turn = between(&d, 0, 360);
            for (int i = 0; i < 4; i++)
                draw_crack(&d, g3d_v2(0.5f, 0.5f), turn + (float)i * 90 + between(&d, -25, 25), between(&d, 0.38f, 0.5f), 0.013f, 2);
            break;
        }
        default: draw_area(&d, o);
        }
        for (int y = 0; y < cell; y++)
            for (int x = 0; x < cell; x++) {
                float sum[3] = { 0, 0, 0 }, nx = 0, ny = 0, cover = 0;
                for (int j = 0; j < fine * fine; j++) {
                    int row = d.size - 1 - (y * fine + j / fine);
                    const dot *at = &d.dots[(size_t)row * (size_t)d.size + (size_t)(x * fine + j % fine)];
                    cover += at->cover;
                    nx += at->nx * at->cover;
                    ny += at->ny * at->cover;
                    for (int k = 0; k < 3; k++)
                        sum[k] += at->color[k] * at->light * at->cover;
                }
                size_t p = 4 * ((size_t)(c / cells * cell + y) * (size_t)size + (size_t)(c % cells * cell + x));
                out[G3D_SET_COLOR]->pixels[p + 3] = to_byte(cover / (float)(fine * fine));
                if (cover <= 0)
                    continue;
                g3d_vec3 n = g3d_normalize(g3d_v3(nx / cover, ny / cover, 1));
                for (int k = 0; k < 3; k++) {
                    out[G3D_SET_COLOR]->pixels[p + (size_t)k] = to_byte(sum[k] / cover);
                    out[G3D_SET_NORMAL]->pixels[p + (size_t)k] = to_byte(g3d_axis(n, k) * 0.5f + 0.5f);
                }
                out[G3D_SET_SURFACE]->pixels[p] = 255;
                out[G3D_SET_SURFACE]->pixels[p + 1] = to_byte(o->roughness);
            }
    }
    free(d.dots);
    bleed(out, size);
}
