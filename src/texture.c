#include "texture.h"
#include "ktx2.h"

#include "stb_image.h"
#include "stb_image_write.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static g3d_image *new_image(const char *name, int width, int height)
{
    g3d_image *image = g3d_alloc(1, sizeof *image);
    snprintf(image->name, sizeof image->name, "%s", name);
    image->width = width;
    image->height = height;
    image->references = 1;
    return image;
}

bool g3d_image_decode(const uint8_t *data, size_t size, const char *name, g3d_image **out)
{
    int width, height, channels;
    if (size > 12 && !memcmp(data, "\xabKTX 20\xbb\r\n\x1a\n", 12)) {
        uint8_t *unpacked = g3d_ktx2_decode(data, size, G3D_MAX_IMAGE_SIZE, &width, &height);
        if (!unpacked)
            return g3d_fail("image '%s' is damaged, or not a KTX2 file of the kind that glTF uses", name);
        *out = new_image(name, width, height);
        free((*out)->pixels);
        (*out)->pixels = unpacked;
        return true;
    }
    if (size > INT_MAX || !stbi_info_from_memory(data, (int)size, &width, &height, &channels))
        return g3d_fail("image '%s' is not a PNG, JPEG or KTX2 file", name);
    if (width > G3D_MAX_IMAGE_SIZE || height > G3D_MAX_IMAGE_SIZE)
        return g3d_fail("image '%s' is %d x %d; the limit is %d", name, width, height, G3D_MAX_IMAGE_SIZE);
    uint8_t *pixels = stbi_load_from_memory(data, (int)size, &width, &height, &channels, 4);
    if (!pixels)
        return g3d_fail("cannot decode image '%s': %s", name, stbi_failure_reason());
    g3d_image *image = new_image(name, width, height);
    image->pixels = g3d_copy(pixels, (size_t)width * (size_t)height, 4);
    stbi_image_free(pixels);
    image->jpeg = size > 2 && data[0] == 0xff && data[1] == 0xd8;
    bool png = size > 4 && memcmp(data, "\x89PNG", 4) == 0;
    if (image->jpeg || png) { /* the only formats glTF accepts */
        image->file = g3d_copy(data, size, 1);
        image->file_size = size;
    }
    *out = image;
    return true;
}

/* Noise that repeats every `period` cells. */
static float tiling_noise(float x, float y, int period_x, int period_y, int seed)
{
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float u = x - (float)ix, v = y - (float)iy, corner[4];
    for (int i = 0; i < 4; i++) {
        uint32_t cx = (uint32_t)(((ix + (i & 1)) % period_x + period_x) % period_x);
        uint32_t cy = (uint32_t)(((iy + (i >> 1)) % period_y + period_y) % period_y);
        corner[i] = (float)(g3d_hash(g3d_hash(g3d_hash((uint32_t)seed) ^ cx) ^ (cy + 7919U)) >> 8) / 16777215.0f;
    }
    u = u * u * (3 - 2 * u);
    v = v * v * (3 - 2 * v);
    float top = corner[0] + (corner[1] - corner[0]) * u, bottom = corner[2] + (corner[3] - corner[2]) * u;
    return top + (bottom - top) * v;
}

static float layered_noise(float u, float v, int cells_x, int cells_y, int seed)
{
    float sum = 0, weight = 0.5f;
    for (int i = 0; i < 4; i++) {
        sum += weight * tiling_noise(u * (float)cells_x, v * (float)cells_y, cells_x, cells_y, seed + i);
        cells_x *= 2;
        cells_y *= 2;
        weight /= 2;
    }
    return sum / 0.9375f;
}

typedef struct {
    float dirt;   /* 0 shows the first colour, 1 the second */
    float height; /* 0 to 1 */
    float gloss;  /* added to the roughness, -1 to 1 */
} sample;

/* `aspect` is how many times wider than tall the area is. */
static sample pattern_at(const g3d_surface *s, float u, float v, float aspect, float pixel)
{
    int seed = s->seed, rows = s->repeat;
    int wide = (int)(aspect * (float)rows + 0.5f);
    wide = wide < 1 ? 1 : wide;
    sample out = { 0, 0.5f, 0 };
    if (s->pattern == G3D_GRADIENT) {
        out.dirt = v;
        return out;
    }
    if (s->pattern == G3D_CHECKER) {
        out.dirt = (float)(((int)(u * (float)wide) + (int)(v * (float)rows)) & 1);
        return out;
    }
    float broad = layered_noise(u, v, wide, rows, seed), fine = layered_noise(u, v, wide * 8, rows * 8, seed + 40);
    if (s->pattern == G3D_ROUGH) {
        float mix = g3d_clamp((broad - 0.5f) * 1.8f + 0.5f, 0, 1);
        out.dirt = g3d_clamp(0.8f * mix + 0.4f * (fine - 0.5f), 0, 1);
        out.height = 1 - (0.75f * mix + 0.25f * fine);
        out.gloss = fine - 0.5f;
        return out;
    }
    if (s->pattern == G3D_METAL) {
        float scratches = layered_noise(u, v, wide, rows * 48, seed + 80);
        float stain = g3d_clamp((broad - 0.55f) * 3, 0, 1);
        out.dirt = g3d_clamp(0.7f * stain + 0.25f * scratches, 0, 1);
        out.height = 0.5f + 0.12f * (scratches - 0.5f) - 0.15f * stain * fine;
        out.gloss = 0.8f * stain + 0.6f * (scratches - 0.5f);
        return out;
    }

    if (s->pattern == G3D_BARK) {
        /* Noise folded at its middle leaves long cracks that split and join. */
        int along = (rows + 3) / 4;
        float bend = u + 0.35f * (broad - 0.5f) / (float)wide;
        float crack = 1 - fabsf(2 * layered_noise(bend, v, wide, along, seed + 20) - 1) * 3;
        float cross = 1 - fabsf(2 * layered_noise(u, v, wide, rows, seed + 60) - 1) * 9;
        crack = fmaxf(g3d_clamp(crack, 0, 1), 0.6f * g3d_clamp(cross, 0, 1));
        float grain = layered_noise(u, v, wide * 8, rows * 2, seed + 40);
        out.dirt = g3d_clamp(0.85f * crack + 0.5f * (grain - 0.35f), 0, 1);
        out.height = g3d_clamp((1 - crack) * 0.75f + 0.35f * grain, 0, 1);
        out.gloss = 0.5f * crack + 0.4f * (grain - 0.5f);
        return out;
    }

    if (s->pattern == G3D_WOOD) {
        /* Rings cut lengthwise: wavy bands that never quite line up. */
        int slow = (wide + 3) / 4;
        float bend = layered_noise(u, v, slow, rows, seed + 20);
        float bands = 0.5f + 0.5f * sinf(2 * G3D_PI * ((float)rows * 2 * v + 3 * bend));
        float grain = layered_noise(u, v, wide, rows * 20, seed + 60);
        out.dirt = g3d_clamp(0.3f * bands + 0.6f * grain - 0.12f + 0.3f * (broad - 0.5f), 0, 1);
        out.height = 0.8f + 0.2f * (grain - 0.5f) - 0.08f * bands;
        out.gloss = 0.5f * (grain - 0.5f) + 0.2f * bands;
        return out;
    }

    bool bricks = s->pattern == G3D_BRICKS;
    int row = (int)(v * (float)rows);
    /* Bricks are twice as long as tall; boards run several times their width. */
    int columns = bricks ? (wide + 1) / 2 : (wide + 5) / 6;
    float shift = bricks ? 0.5f * (float)(row & 1) : (float)(g3d_hash((uint32_t)(row + seed * 31)) & 255) / 256.0f;
    float across = u * (float)columns + shift;
    int column = (int)across % columns;
    float in_row = v * (float)rows - (float)row, in_column = across - floorf(across);
    float cell = 1.0f / (float)rows; /* joints are sized by the row height */
    float joint = fminf(fminf(in_row, 1 - in_row) * cell, fminf(in_column, 1 - in_column) * aspect / (float)columns);
    float width = fmaxf(cell * (bricks ? 0.06f : 0.025f), 1.2f * pixel);
    float gap = 1 - g3d_clamp(joint / width - 0.3f, 0, 1);
    float tone = (float)(g3d_hash(g3d_hash((uint32_t)(row * 131 + column)) ^ (uint32_t)seed) & 255) / 255.0f;
    float grain = bricks ? fine : layered_noise(u, v, wide, rows * 16, seed + row * 7);
    out.dirt = g3d_clamp(fmaxf(gap, 0.3f * tone + 0.5f * grain - 0.1f + 0.3f * (broad - 0.5f)), 0, 1);
    out.height = (1 - gap) * (0.8f + 0.1f * tone + (bricks ? 0.2f : 0.14f) * (grain - 0.5f));
    out.gloss = 0.5f * gap + 0.5f * (grain - 0.5f);
    return out;
}

void g3d_image_set(const char *name, int size, g3d_image *out[G3D_SET_COUNT])
{
    static const char *suffix[G3D_SET_COUNT] = { "color", "normal", "surface" };
    size_t side = (size_t)size;
    for (int i = 0; i < G3D_SET_COUNT; i++) {
        char full[G3D_NAME_MAX];
        snprintf(full, sizeof full, "%.*s_%s", G3D_NAME_MAX - 12, name, suffix[i]);
        out[i] = new_image(full, size, size);
        out[i]->pixels = g3d_alloc(side * side, 4);
        for (size_t p = 0; p < side * side; p++)
            out[i]->pixels[4 * p + 3] = 255;
    }
}

/* Where rust, moss or flaked paint sits: more likely where this is higher. */
static float patch_noise(const g3d_surface *s, float u, float v, float aspect)
{
    int wide = (int)(aspect * 3 + 0.5f);
    wide = wide < 1 ? 1 : wide;
    return 0.8f * layered_noise(u, v, wide, 3, s->seed + 120) + 0.2f * layered_noise(u, v, wide * 8, 24, s->seed + 140);
}

static int compare_floats(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* The noise level above which the wanted share of the surface lies. */
static float patch_level(const g3d_surface *s, float aspect)
{
    enum { GRID = 48 };
    float *all = g3d_alloc(GRID * GRID, sizeof *all);
    for (int i = 0; i < GRID * GRID; i++)
        all[i] = patch_noise(s, ((float)(i % GRID) + 0.5f) / GRID, ((float)(i / GRID) + 0.5f) / GRID, aspect);
    qsort(all, GRID * GRID, sizeof *all, compare_floats);
    int at = (int)((1 - s->patches) * GRID * GRID);
    float level = s->patches >= 1 ? -1 : all[at < GRID * GRID ? at : GRID * GRID - 1];
    free(all);
    return level;
}

void g3d_surface_images(const char *name, const g3d_surface *surfaces, int count, int size,
                        g3d_image *out[G3D_SET_COUNT])
{
    size_t side = (size_t)size;
    g3d_image_set(name, size, out);
    float *height = g3d_alloc(side * side, sizeof *height), *bump = g3d_alloc(side, sizeof *bump);
    float total = 0, top = 0;
    for (int i = 0; i < count; i++)
        total += surfaces[i].height;
    int current = 0, measured = -1;
    float level = 0;
    for (int y = 0; y < size; y++) {
        float t = ((float)y + 0.5f) / (float)size;
        while (current + 1 < count && t >= top + surfaces[current].height / total)
            top += surfaces[current++].height / total;
        const g3d_surface *s = &surfaces[current];
        float share = s->height / total, padding = count > 1 ? G3D_STRIP_PADDING : 0;
        float inner = share - 2 * padding;
        float v = g3d_clamp((t - top - padding) / inner, 0, 0.99999f);
        bump[y] = s->bump;
        if (s->patches > 0 && measured != current) {
            level = patch_level(s, 1 / inner);
            measured = current;
        }
        for (int x = 0; x < size; x++) {
            size_t p = (size_t)y * side + (size_t)x;
            sample at = pattern_at(s, ((float)x + 0.5f) / (float)size, v, 1 / inner, 1 / (inner * (float)size));
            float patch = 0, grain = 0;
            if (s->patches > 0) {
                float u = ((float)x + 0.5f) / (float)size;
                patch = g3d_clamp((patch_noise(s, u, v, 1 / inner) - level) / 0.03f + 0.5f, 0, 1);
                grain = layered_noise(u, v, (int)(24 / inner + 0.5f), 24, s->seed + 160);
                at.height += patch * 0.5f * (grain - 0.4f);
            }
            height[p] = at.height;
            uint8_t *color = out[G3D_SET_COLOR]->pixels + 4 * p, *surface = out[G3D_SET_SURFACE]->pixels + 4 * p;
            for (int i = 0; i < 3; i++) {
                float a = (float)(s->color >> (16 - 8 * i) & 255), b = (float)(s->color2 >> (16 - 8 * i) & 255);
                float mixed = a + (b - a) * at.dirt, cover = (float)(s->patch_color >> (16 - 8 * i) & 255) * (0.65f + 0.6f * grain);
                color[i] = (uint8_t)g3d_clamp(mixed + (cover - mixed) * patch + 0.5f, 0, 255);
            }
            float occlusion = 1 - 0.5f * s->bump * g3d_clamp(1 - 2 * at.height, 0, 1);
            float roughness = g3d_clamp(s->roughness + 0.3f * at.gloss, 0.05f, 1);
            roughness += (0.9f - roughness) * patch;
            surface[0] = (uint8_t)(255 * occlusion + 0.5f);
            surface[1] = (uint8_t)(255 * roughness + 0.5f);
            surface[2] = (uint8_t)(patch > 0.5f ? 0 : 255 * s->metallic + 0.5f);
        }
    }
    /* Slopes are measured per texture width, so size does not change the look. */
    float strength = (float)size / 512.0f * 6.0f;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            size_t row = (size_t)y * side;
            size_t up = (size_t)((y + size - 1) % size) * side, down = (size_t)((y + 1) % size) * side;
            if (count > 1) {
                up = y ? row - side : row;
                down = y + 1 < size ? row + side : row;
            }
            float dx = height[row + (size_t)((x + 1) % size)] - height[row + (size_t)((x + size - 1) % size)];
            float dy = height[down + (size_t)x] - height[up + (size_t)x];
            /* Green points up in glTF, which is towards smaller V. */
            g3d_vec3 n = g3d_normalize(g3d_v3(-dx * strength * bump[y], dy * strength * bump[y], 1));
            uint8_t *pixel = out[G3D_SET_NORMAL]->pixels + 4 * (row + (size_t)x);
            pixel[0] = (uint8_t)((n.x * 0.5f + 0.5f) * 255 + 0.5f);
            pixel[1] = (uint8_t)((n.y * 0.5f + 0.5f) * 255 + 0.5f);
            pixel[2] = (uint8_t)((n.z * 0.5f + 0.5f) * 255 + 0.5f);
        }
    free(bump);
    free(height);
}

g3d_image *g3d_image_retain(g3d_image *image)
{
    image->references++;
    return image;
}

void g3d_image_release(g3d_image *image)
{
    if (!image || --image->references)
        return;
    free(image->pixels);
    free(image->file);
    free(image);
}

typedef struct { uint8_t *data; int size, capacity; } byte_buffer;

static void write_bytes(void *context, void *data, int size)
{
    byte_buffer *buffer = context;
    G3D_RESERVE(buffer->data, buffer->capacity, buffer->size + size);
    memcpy(buffer->data + buffer->size, data, (size_t)size);
    buffer->size += size;
}

bool g3d_png_encode(const uint8_t *pixels, int width, int height, int channels, uint8_t **data, size_t *size)
{
    byte_buffer buffer = { 0 };
    if (!stbi_write_png_to_func(write_bytes, &buffer, width, height, channels, pixels, width * channels))
        return g3d_fail("cannot encode a %d x %d PNG", width, height);
    *data = buffer.data;
    *size = (size_t)buffer.size;
    return true;
}

static int power_of_two(int size, int limit)
{
    int result = 1;
    while (result * 2 <= limit && result * 4 <= size * 3) /* round to the nearest */
        result *= 2;
    return result;
}

/* Averages the source pixels under each new pixel, blending between
   neighbours when enlarging. */
static uint8_t *resize(const g3d_image *image, int width, int height)
{
    uint8_t *out = g3d_alloc((size_t)width * (size_t)height, 4);
    float step_x = (float)image->width / (float)width, step_y = (float)image->height / (float)height;
    int taps_x = (int)ceilf(fmaxf(step_x, 1)) * 2, taps_y = (int)ceilf(fmaxf(step_y, 1)) * 2;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++) {
            float sum[4] = { 0 };
            for (int j = 0; j < taps_y; j++)
                for (int i = 0; i < taps_x; i++) {
                    int sx = (int)(((float)x + ((float)i + 0.5f) / (float)taps_x) * step_x);
                    int sy = (int)(((float)y + ((float)j + 0.5f) / (float)taps_y) * step_y);
                    sx = sx < image->width ? sx : image->width - 1;
                    sy = sy < image->height ? sy : image->height - 1;
                    const uint8_t *pixel = image->pixels + 4 * ((size_t)sy * (size_t)image->width + (size_t)sx);
                    for (int k = 0; k < 4; k++)
                        sum[k] += pixel[k];
                }
            for (int k = 0; k < 4; k++)
                out[4 * ((size_t)y * (size_t)width + (size_t)x) + (size_t)k] =
                    (uint8_t)(sum[k] / (float)(taps_x * taps_y) + 0.5f);
        }
    return out;
}

/* Shrinking makes thin leaves fade below the cut-off and vanish. Strengthening
   what is left keeps the visible share as it was. */
static void keep_coverage(const g3d_image *image, uint8_t *pixels, size_t count)
{
    size_t all = (size_t)image->width * (size_t)image->height, before = 0;
    int histogram[256] = { 0 };
    for (size_t i = 0; i < all; i++)
        before += image->pixels[4 * i + 3] >= 128;
    if (before == all)
        return;
    for (size_t i = 0; i < count; i++)
        histogram[pixels[4 * i + 3]]++;
    size_t wanted = (size_t)((double)before / (double)all * (double)count + 0.5), seen = 0;
    int level = 255;
    while (level > 16 && seen + (size_t)histogram[level] < wanted)
        seen += (size_t)histogram[level--];
    float scale = fmaxf(128.0f / (float)level, 1);
    for (size_t i = 0; i < count; i++)
        pixels[4 * i + 3] = (uint8_t)fminf((float)pixels[4 * i + 3] * scale, 255);
}

bool g3d_image_encode(const g3d_image *image, int limit, uint8_t **data, size_t *size, int *width, int *height)
{
    *width = power_of_two(image->width, limit);
    *height = power_of_two(image->height, limit);
    bool same_size = *width == image->width && *height == image->height;
    if (same_size && image->file) {
        *data = g3d_copy(image->file, image->file_size, 1);
        *size = image->file_size;
        return true;
    }
    uint8_t *scaled = same_size ? NULL : resize(image, *width, *height);
    const uint8_t *pixels = scaled ? scaled : image->pixels;
    size_t count = (size_t)*width * (size_t)*height;
    if (scaled)
        keep_coverage(image, scaled, count);
    bool ok;
    if (image->jpeg) {
        byte_buffer buffer = { 0 };
        ok = stbi_write_jpg_to_func(write_bytes, &buffer, *width, *height, 4, pixels, 90) != 0 ||
             g3d_fail("cannot encode image '%s'", image->name);
        *data = buffer.data;
        *size = (size_t)buffer.size;
    } else {
        bool opaque = true;
        for (size_t i = 0; i < count && opaque; i++)
            opaque = pixels[4 * i + 3] == 255;
        int channels = opaque ? 3 : 4;
        uint8_t *packed = g3d_alloc(count, (size_t)channels);
        for (size_t i = 0; i < count; i++)
            memcpy(packed + i * (size_t)channels, pixels + 4 * i, (size_t)channels);
        ok = g3d_png_encode(packed, *width, *height, channels, data, size);
        free(packed);
    }
    free(scaled);
    return ok;
}

bool g3d_image_encode_ktx2(const g3d_image *image, int limit, bool srgb, bool normals, uint8_t **data, size_t *size, int *width,
                           int *height, bool *alpha)
{
    *width = power_of_two(image->width, limit);
    *height = power_of_two(image->height, limit);
    *width = *width < 4 ? 4 : *width; /* compressed blocks are 4 pixels wide */
    *height = *height < 4 ? 4 : *height;
    *alpha = false;
    for (size_t i = 0; i < (size_t)image->width * (size_t)image->height && !*alpha; i++)
        *alpha = image->pixels[4 * i + 3] < 255;
    g3d_ktx2_level levels[16];
    int count = 0;
    for (int w = *width, h = *height; count < 16; w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1) {
        uint8_t *pixels = resize(image, w, h);
        size_t total = (size_t)w * (size_t)h;
        if (*alpha)
            keep_coverage(image, pixels, total);
        for (size_t i = 0; normals && i < total; i++) {
            uint8_t *p = pixels + 4 * i;
            g3d_vec3 n = g3d_normalize(g3d_v3((float)p[0] - 127.5f, (float)p[1] - 127.5f, (float)p[2] - 127.5f));
            p[0] = (uint8_t)(127.5f * n.x + 128);
            p[1] = (uint8_t)(127.5f * n.y + 128);
            p[2] = (uint8_t)(127.5f * n.z + 128);
        }
        g3d_ktx2_level level = { pixels, w, h };
        levels[count++] = level;
        if (w == 1 && h == 1)
            break;
    }
    g3d_ktx2_options options = { .srgb = srgb, .fine = normals, .alpha = *alpha };
    *data = g3d_ktx2_encode(levels, count, options, size);
    for (int i = 0; i < count; i++)
        free((void *)levels[i].pixels);
    return *data || g3d_fail("cannot compress image '%s'", image->name);
}
