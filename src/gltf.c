#include "gltf.h"
#include "animation.h"

#include "cgltf.h"
#include "meshoptimizer.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void warn(cJSON *warnings, const char *format, ...)
{
    char text[400];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    cJSON *item;
    cJSON_ArrayForEach(item, warnings) if (!strcmp(item->valuestring, text)) return;
    cJSON_AddItemToArray(warnings, cJSON_CreateString(text));
}

/* ---- Writing ---- */

typedef struct {
    cJSON *root, *views, *accessors;
    uint8_t *data;
    int size, capacity;
    bool packed;     /* compress meshes */
    int plain;       /* bytes that packed data takes when unpacked */
    float unit;      /* metres of a packed position's full range */
    bool quantized;
} writer;

static int add_view(writer *w, const void *data, size_t size, int stride, int target)
{
    int padded = w->size + (int)((size + 3) & ~(size_t)3);
    G3D_RESERVE(w->data, w->capacity, padded);
    memcpy(w->data + w->size, data, size);
    memset(w->data + w->size + size, 0, (size_t)(padded - w->size) - size);
    cJSON *view = cJSON_CreateObject();
    cJSON_AddNumberToObject(view, "buffer", 0);
    cJSON_AddNumberToObject(view, "byteOffset", w->size);
    cJSON_AddNumberToObject(view, "byteLength", (double)size);
    if (stride)
        cJSON_AddNumberToObject(view, "byteStride", stride);
    if (target)
        cJSON_AddNumberToObject(view, "target", target);
    cJSON_AddItemToArray(w->views, view);
    w->size = padded;
    return cJSON_GetArraySize(w->views) - 1;
}

/* Adds data that the reader unpacks into an imaginary second buffer. */
static int add_packed_view(writer *w, const void *encoded, size_t size, int count, int stride, const char *mode, const char *filter,
                           int target)
{
    int number = add_view(w, encoded, size, 0, 0);
    cJSON *view = cJSON_GetArrayItem(w->views, number), *packed = cJSON_CreateObject();
    cJSON_AddItemToObject(packed, "buffer", cJSON_DetachItemFromObject(view, "buffer"));
    cJSON_AddItemToObject(packed, "byteOffset", cJSON_DetachItemFromObject(view, "byteOffset"));
    cJSON_AddItemToObject(packed, "byteLength", cJSON_DetachItemFromObject(view, "byteLength"));
    cJSON_AddNumberToObject(packed, "byteStride", stride);
    cJSON_AddNumberToObject(packed, "count", count);
    cJSON_AddStringToObject(packed, "mode", mode);
    if (filter)
        cJSON_AddStringToObject(packed, "filter", filter);
    cJSON_AddNumberToObject(view, "buffer", 1);
    cJSON_AddNumberToObject(view, "byteOffset", w->plain);
    cJSON_AddNumberToObject(view, "byteLength", (double)count * stride);
    if (target == 34962)
        cJSON_AddNumberToObject(view, "byteStride", stride);
    cJSON_AddNumberToObject(view, "target", target);
    cJSON_AddItemToObject(cJSON_AddObjectToObject(view, "extensions"), "EXT_meshopt_compression", packed);
    w->plain += (count * stride + 3) & ~3;
    return number;
}

static int add_packed_vertices(writer *w, const void *data, int count, int stride, const char *filter)
{
    size_t bound = meshopt_encodeVertexBufferBound((size_t)count, (size_t)stride);
    uint8_t *encoded = g3d_alloc(bound, 1);
    /* Version 0, because the extension demands it. */
    size_t size = meshopt_encodeVertexBufferLevel(encoded, bound, data, (size_t)count, (size_t)stride, 2, 0);
    int view = add_packed_view(w, encoded, size, count, stride, "ATTRIBUTES", filter, 34962);
    free(encoded);
    return view;
}

static cJSON *add_accessor(writer *w, int view, size_t offset, int component, int count, const char *type)
{
    cJSON *accessor = cJSON_CreateObject();
    cJSON_AddNumberToObject(accessor, "bufferView", view);
    if (offset)
        cJSON_AddNumberToObject(accessor, "byteOffset", (double)offset);
    cJSON_AddNumberToObject(accessor, "componentType", component);
    cJSON_AddNumberToObject(accessor, "count", count);
    cJSON_AddStringToObject(accessor, "type", type);
    cJSON_AddItemToArray(w->accessors, accessor);
    return accessor;
}

static int last_accessor(const writer *w) { return cJSON_GetArraySize(w->accessors) - 1; }

static cJSON *float_array(const float *values, int count)
{
    cJSON *array = cJSON_CreateArray();
    for (int i = 0; i < count; i++)
        cJSON_AddItemToArray(array, cJSON_CreateNumber(values[i]));
    return array;
}

static void add_bounds(cJSON *accessor, g3d_bounds bounds)
{
    cJSON_AddItemToObject(accessor, "min", float_array(&bounds.min.x, 3));
    cJSON_AddItemToObject(accessor, "max", float_array(&bounds.max.x, 3));
}

static int add_indices(writer *w, const unsigned *indices, int count, int vertex_count)
{
    int view;
    bool small = vertex_count <= 65535;
    if (w->packed) {
        size_t bound = meshopt_encodeIndexBufferBound((size_t)count, (size_t)vertex_count);
        uint8_t *encoded = g3d_alloc(bound, 1);
        size_t size = meshopt_encodeIndexBuffer(encoded, bound, indices, (size_t)count);
        view = add_packed_view(w, encoded, size, count, small ? 2 : 4, "TRIANGLES", NULL, 34963);
        free(encoded);
    } else if (small) {
        uint16_t *narrow = g3d_alloc((size_t)count, sizeof *narrow);
        for (int i = 0; i < count; i++)
            narrow[i] = (uint16_t)indices[i];
        view = add_view(w, narrow, (size_t)count * sizeof *narrow, 0, 34963);
        free(narrow);
    } else {
        view = add_view(w, indices, (size_t)count * sizeof *indices, 0, 34963);
    }
    add_accessor(w, view, 0, small ? 5123 : 5125, count, "SCALAR");
    return last_accessor(w);
}

static int16_t to_short(float v) { return (int16_t)(32767 * g3d_clamp(v, -1, 1) + (v < 0 ? -0.5f : 0.5f)); }

/* Joint numbers and weights, as they are stored in the file. */
static void skin_bytes(const g3d_vertex *v, const int *skin, uint8_t joints[4], uint8_t weights[4])
{
    for (int k = 0; k < 4; k++) {
        joints[k] = v->skin.weight[k] ? (uint8_t)skin[v->skin.joint[k]] : 0;
        weights[k] = k || v->skin.weight[0] ? v->skin.weight[k] : 255;
    }
}

static uint8_t shade_byte(const g3d_vertex *v) { return (uint8_t)(255 * g3d_clamp(v->shade, 0, 1) + 0.5f); }

/* A direction to the side for vertices without a tangent. */
static void safe_tangent(const g3d_vertex *v, float t[4])
{
    g3d_vec3 unit = g3d_normalize(g3d_v3(v->tangent[0], v->tangent[1], v->tangent[2]));
    if (g3d_dot(unit, unit) < 0.5f)
        unit = g3d_normalize(g3d_cross(v->normal, fabsf(v->normal.y) < 0.9f ? g3d_v3(0, 1, 0) : g3d_v3(1, 0, 0)));
    memcpy(t, &unit, sizeof unit);
    t[3] = v->tangent[3] < 0 ? -1.0f : 1.0f;
}

/* The same vertices in half the memory: 16 bits for positions and UVs, 8 for
   directions. Each kind of data gets its own piece, which packs better. */
static void packed_attributes(writer *w, cJSON *attributes, const g3d_part *part, bool tangents, bool shaded, const int *skin)
{
    int count = part->vertex_count;
    int16_t(*places)[4] = g3d_alloc((size_t)count, sizeof *places);
    float(*wide)[4] = g3d_alloc((size_t)count, sizeof *wide);
    uint8_t(*bytes)[4] = g3d_alloc((size_t)count, sizeof *bytes), (*weights)[4] = g3d_alloc((size_t)count, sizeof *weights);
    int low[3] = { 32767, 32767, 32767 }, high[3] = { -32767, -32767, -32767 };
    bool tiles = false;
    for (int i = 0; i < count; i++) {
        const g3d_vertex *v = &part->vertices[i];
        for (int a = 0; a < 3; a++) {
            places[i][a] = to_short(g3d_axis(v->position, a) / w->unit);
            low[a] = places[i][a] < low[a] ? places[i][a] : low[a];
            high[a] = places[i][a] > high[a] ? places[i][a] : high[a];
        }
        tiles = tiles || v->uv.x < 0 || v->uv.x > 1 || v->uv.y < 0 || v->uv.y > 1;
        memcpy(wide[i], &v->normal, sizeof v->normal);
    }
    cJSON *position = add_accessor(w, add_packed_vertices(w, places, count, 8, NULL), 0, 5122, count, "VEC3");
    cJSON_AddBoolToObject(position, "normalized", true);
    cJSON_AddItemToObject(position, "min", cJSON_CreateIntArray(low, 3));
    cJSON_AddItemToObject(position, "max", cJSON_CreateIntArray(high, 3));
    cJSON_AddNumberToObject(attributes, "POSITION", last_accessor(w));

    meshopt_encodeFilterOct(bytes, (size_t)count, 4, 8, &wide[0][0]);
    cJSON_AddBoolToObject(add_accessor(w, add_packed_vertices(w, bytes, count, 4, "OCTAHEDRAL"), 0, 5120, count, "VEC3"), "normalized", true);
    cJSON_AddNumberToObject(attributes, "NORMAL", last_accessor(w));

    if (tiles) { /* 16 bits reach from 0 to 1 only */
        float(*uvs)[2] = g3d_alloc((size_t)count, sizeof *uvs);
        for (int i = 0; i < count; i++)
            memcpy(uvs[i], &part->vertices[i].uv, sizeof uvs[i]);
        meshopt_encodeFilterExp(uvs, (size_t)count, 8, 17, &uvs[0][0], meshopt_EncodeExpSeparate);
        add_accessor(w, add_packed_vertices(w, uvs, count, 8, "EXPONENTIAL"), 0, 5126, count, "VEC2");
        free(uvs);
    } else {
        uint16_t(*uvs)[2] = g3d_alloc((size_t)count, sizeof *uvs);
        for (int i = 0; i < count; i++) {
            uvs[i][0] = (uint16_t)(65535 * part->vertices[i].uv.x + 0.5f);
            uvs[i][1] = (uint16_t)(65535 * part->vertices[i].uv.y + 0.5f);
        }
        cJSON_AddBoolToObject(add_accessor(w, add_packed_vertices(w, uvs, count, 4, NULL), 0, 5123, count, "VEC2"), "normalized", true);
        free(uvs);
    }
    cJSON_AddNumberToObject(attributes, "TEXCOORD_0", last_accessor(w));

    if (tangents) {
        for (int i = 0; i < count; i++)
            safe_tangent(&part->vertices[i], wide[i]);
        meshopt_encodeFilterOct(bytes, (size_t)count, 4, 8, &wide[0][0]);
        cJSON_AddBoolToObject(add_accessor(w, add_packed_vertices(w, bytes, count, 4, "OCTAHEDRAL"), 0, 5120, count, "VEC4"), "normalized", true);
        cJSON_AddNumberToObject(attributes, "TANGENT", last_accessor(w));
    }
    if (shaded) {
        for (int i = 0; i < count; i++) {
            bytes[i][0] = bytes[i][1] = bytes[i][2] = shade_byte(&part->vertices[i]);
            bytes[i][3] = 255;
        }
        cJSON_AddBoolToObject(add_accessor(w, add_packed_vertices(w, bytes, count, 4, NULL), 0, 5121, count, "VEC4"), "normalized", true);
        cJSON_AddNumberToObject(attributes, "COLOR_0", last_accessor(w));
    }
    if (skin) {
        for (int i = 0; i < count; i++)
            skin_bytes(&part->vertices[i], skin, bytes[i], weights[i]);
        add_accessor(w, add_packed_vertices(w, bytes, count, 4, NULL), 0, 5121, count, "VEC4");
        cJSON_AddNumberToObject(attributes, "JOINTS_0", last_accessor(w));
        cJSON_AddBoolToObject(add_accessor(w, add_packed_vertices(w, weights, count, 4, NULL), 0, 5121, count, "VEC4"), "normalized", true);
        cJSON_AddNumberToObject(attributes, "WEIGHTS_0", last_accessor(w));
    }
    w->quantized = true;
    free(places);
    free(wide);
    free(bytes);
    free(weights);
}

/* `skin` gives the number in the file for each joint, or is NULL. Vertices that
   no joint moves then follow the first one. */
static cJSON *part_primitive(writer *w, const g3d_part *part, const int *material_map, const int *skin)
{
    cJSON *primitive = cJSON_CreateObject(), *attributes = cJSON_AddObjectToObject(primitive, "attributes");
    /* Only what this part uses: tangents need a normal map, colours a shadow. */
    bool tangents = false, shaded = false, skinned = skin != NULL;
    for (int i = 0; i < part->vertex_count; i++) {
        tangents = tangents || part->vertices[i].tangent[3] != 0;
        shaded = shaded || part->vertices[i].shade < 1;
    }
    if (w->packed) {
        packed_attributes(w, attributes, part, tangents, shaded, skin);
        cJSON_AddNumberToObject(primitive, "indices", add_indices(w, part->indices, part->index_count, part->vertex_count));
        if (part->material >= 0)
            cJSON_AddNumberToObject(primitive, "material", material_map[part->material]);
        return primitive;
    }
    size_t tangent_at = 32, color_at = tangents ? 48 : 32, skin_at = color_at + (shaded ? 4 : 0);
    size_t stride = skin_at + (skinned ? 8 : 0);
    uint8_t *packed = g3d_alloc((size_t)part->vertex_count, stride);
    for (int i = 0; i < part->vertex_count; i++) {
        const g3d_vertex *v = &part->vertices[i];
        uint8_t *out = packed + (size_t)i * stride;
        memcpy(out, v, 32);
        if (tangents) {
            float t[4];
            safe_tangent(v, t);
            memcpy(out + tangent_at, t, sizeof t);
        }
        if (shaded) {
            uint8_t shade = shade_byte(v);
            const uint8_t color[4] = { shade, shade, shade, 255 };
            memcpy(out + color_at, color, sizeof color);
        }
        if (skinned)
            skin_bytes(v, skin, out + skin_at, out + skin_at + 4);
    }
    int view = add_view(w, packed, (size_t)part->vertex_count * stride, (int)stride, 34962);
    free(packed);
    g3d_bounds bounds = g3d_bounds_empty();
    for (int i = 0; i < part->vertex_count; i++)
        g3d_bounds_add(&bounds, part->vertices[i].position);
    add_bounds(add_accessor(w, view, 0, 5126, part->vertex_count, "VEC3"), bounds);
    cJSON_AddNumberToObject(attributes, "POSITION", last_accessor(w));
    add_accessor(w, view, offsetof(g3d_vertex, normal), 5126, part->vertex_count, "VEC3");
    cJSON_AddNumberToObject(attributes, "NORMAL", last_accessor(w));
    add_accessor(w, view, offsetof(g3d_vertex, uv), 5126, part->vertex_count, "VEC2");
    cJSON_AddNumberToObject(attributes, "TEXCOORD_0", last_accessor(w));
    if (tangents) {
        add_accessor(w, view, tangent_at, 5126, part->vertex_count, "VEC4");
        cJSON_AddNumberToObject(attributes, "TANGENT", last_accessor(w));
    }
    if (shaded) {
        cJSON_AddBoolToObject(add_accessor(w, view, color_at, 5121, part->vertex_count, "VEC4"), "normalized", true);
        cJSON_AddNumberToObject(attributes, "COLOR_0", last_accessor(w));
    }
    if (skinned) {
        add_accessor(w, view, skin_at, 5121, part->vertex_count, "VEC4");
        cJSON_AddNumberToObject(attributes, "JOINTS_0", last_accessor(w));
        cJSON_AddBoolToObject(add_accessor(w, view, skin_at + 4, 5121, part->vertex_count, "VEC4"), "normalized", true);
        cJSON_AddNumberToObject(attributes, "WEIGHTS_0", last_accessor(w));
    }
    cJSON_AddNumberToObject(primitive, "indices", add_indices(w, part->indices, part->index_count, part->vertex_count));
    if (part->material >= 0)
        cJSON_AddNumberToObject(primitive, "material", material_map[part->material]);
    return primitive;
}

static cJSON *collision_primitive(writer *w, const g3d_mesh *mesh)
{
    cJSON *primitive = cJSON_CreateObject(), *attributes = cJSON_AddObjectToObject(primitive, "attributes");
    int count = 3 * g3d_mesh_triangles(mesh), used = 0;
    unsigned *indices = g3d_alloc((size_t)count, sizeof *indices);
    int *corners = g3d_alloc((size_t)count, sizeof *corners);
    for (int f = 0; f < mesh->face_count; f++) {
        g3d_face_triangulate(mesh, f, corners);
        for (int i = 0; i < 3 * (mesh->faces[f].count - 2); i++)
            indices[used++] = (unsigned)mesh->corners[mesh->faces[f].first + corners[i]].vertex;
    }
    int view = add_view(w, mesh->verts, (size_t)mesh->vert_count * sizeof *mesh->verts, 0, 34962);
    add_bounds(add_accessor(w, view, 0, 5126, mesh->vert_count, "VEC3"), g3d_mesh_bounds(mesh));
    cJSON_AddNumberToObject(attributes, "POSITION", last_accessor(w));
    cJSON_AddNumberToObject(primitive, "indices", add_indices(w, indices, count, mesh->vert_count));
    free(corners);
    free(indices);
    return primitive;
}

static void use_extension(writer *w, const char *name, bool required)
{
    for (int i = 0; i < (required ? 2 : 1); i++) {
        const char *key = i ? "extensionsRequired" : "extensionsUsed";
        cJSON *list = cJSON_GetObjectItem(w->root, key);
        cJSON_AddItemToArray(list ? list : cJSON_AddArrayToObject(w->root, key), cJSON_CreateString(name));
    }
}

/* Letters, digits, dot, dash and underscore only, so names work as files on
   every system and need no escaping in a URI. */
static void safe_file_name(const g3d_scene *scene, int image, bool ktx2, char *out, size_t size)
{
    char stem[G3D_NAME_MAX];
    snprintf(stem, sizeof stem, "%s", scene->images[image]->name);
    bool changed = false;
    for (char *c = stem; *c; c++)
        if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') {
            *c = '_';
            changed = true;
        }
    char number[16] = "";
    if (changed)
        snprintf(number, sizeof number, "_%d", image);
    snprintf(out, size, "%s%s.%s", stem, number, ktx2 ? "ktx2" : scene->images[image]->jpeg ? "jpg" : "png");
}

static bool write_images(writer *w, const g3d_scene *scene, const g3d_export *options, const bool *used,
                         int *image_map, cJSON *report, cJSON *warnings)
{
    cJSON *images = cJSON_CreateArray(), *listed = cJSON_AddArrayToObject(report, "textures");
    double pixels = 0, bytes = 0, on_phone = 0;
    int count = 0;
    bool ok = true;
    for (int i = 0; ok && i < scene->image_count; i++) {
        if (!used[i])
            continue;
        const g3d_image *image = scene->images[i];
        uint8_t *data;
        size_t size;
        int width, height;
        if (options->pack_textures) {
            bool colors = false, normals = false, alpha;
            for (int m = 0; m < scene->material_count; m++) {
                const int *maps = scene->materials[m].maps;
                colors = colors || maps[G3D_MAP_COLOR] == i || maps[G3D_MAP_EMISSIVE] == i;
                normals = normals || maps[G3D_MAP_NORMAL] == i;
            }
            ok = g3d_image_encode_ktx2(image, options->max_texture, colors && !normals, normals, &data, &size, &width, &height, &alpha);
            /* ASTC 4x4 or ETC2 with alpha take a byte per pixel, plain ETC2 half of that. */
            on_phone += (double)width * height * (normals || (ok && alpha) ? 1 : 0.5);
        } else {
            ok = g3d_image_encode(image, options->max_texture, &data, &size, &width, &height);
        }
        if (!ok)
            break;
        if (width != image->width || height != image->height)
            warn(warnings, "texture '%s' was resized from %d x %d to %d x %d", image->name, image->width, image->height,
                 width, height);
        cJSON *json = cJSON_CreateObject(), *entry = cJSON_CreateObject();
        cJSON_AddItemToArray(images, json);
        cJSON_AddItemToArray(listed, entry);
        cJSON_AddStringToObject(json, "name", image->name);
        cJSON_AddStringToObject(entry, "name", image->name);
        cJSON_AddItemToObject(entry, "size", float_array((float[2]){ (float)width, (float)height }, 2));
        if (options->textures) {
            char file[G3D_NAME_MAX + 32], uri[512], path[1024];
            safe_file_name(scene, i, options->pack_textures, file, sizeof file);
            snprintf(uri, sizeof uri, "%s/%s", options->textures, file);
            if (options->path) {
                const char *slash = strrchr(options->path, '/'), *back = strrchr(options->path, '\\');
                slash = back > slash ? back : slash;
                snprintf(path, sizeof path, "%.*s%s", slash ? (int)(slash + 1 - options->path) : 0, options->path, uri);
                ok = g3d_write_file(path, data, size);
            }
            cJSON_AddStringToObject(json, "uri", uri);
            cJSON_AddStringToObject(entry, "file", uri);
        } else {
            cJSON_AddNumberToObject(json, "bufferView", add_view(w, data, size, 0, 0));
        }
        cJSON_AddStringToObject(json, "mimeType", options->pack_textures ? "image/ktx2" : image->jpeg ? "image/jpeg" : "image/png");
        image_map[i] = count++;
        pixels += (double)width * height;
        bytes += (double)size;
        free(data);
    }
    if (count) {
        cJSON *samplers = cJSON_AddArrayToObject(w->root, "samplers"), *sampler = cJSON_CreateObject();
        cJSON_AddItemToArray(samplers, sampler);
        cJSON_AddNumberToObject(sampler, "magFilter", 9729);
        cJSON_AddNumberToObject(sampler, "minFilter", 9987);
        cJSON *textures = cJSON_AddArrayToObject(w->root, "textures");
        for (int i = 0; i < count; i++) {
            cJSON *texture = cJSON_CreateObject();
            cJSON_AddNumberToObject(texture, "sampler", 0);
            cJSON *extensions = options->pack_textures ? cJSON_AddObjectToObject(texture, "extensions") : NULL;
            cJSON_AddNumberToObject(extensions ? cJSON_AddObjectToObject(extensions, "KHR_texture_basisu") : texture, "source", i);
            cJSON_AddItemToArray(textures, texture);
        }
        cJSON_AddItemToObject(w->root, "images", images);
        if (options->pack_textures)
            use_extension(w, "KHR_texture_basisu", true);
    } else {
        cJSON_Delete(images);
    }
    cJSON_AddNumberToObject(report, "texture_bytes", bytes);
    /* With mipmaps. ASTC 6x6 stores 36 pixels in 16 bytes. */
    cJSON_AddNumberToObject(report, "texture_memory_kb_uncompressed", floor(pixels * 4 * 4 / 3 / 1024 + 0.5));
    if (options->pack_textures)
        cJSON_AddNumberToObject(report, "texture_memory_kb_on_phones", floor(on_phone * 4 / 3 / 1024 + 0.5));
    else
        cJSON_AddNumberToObject(report, "texture_memory_kb_astc_6x6", floor(pixels * 16 / 36 * 4 / 3 / 1024 + 0.5));
    return ok;
}

static void add_map(cJSON *parent, const char *name, const g3d_material *material, g3d_map map, const int *image_map)
{
    if (material->maps[map] >= 0)
        cJSON_AddNumberToObject(cJSON_AddObjectToObject(parent, name), "index", image_map[material->maps[map]]);
}

static cJSON *material_json(const g3d_material *m, const int *image_map)
{
    cJSON *json = cJSON_CreateObject(), *pbr = cJSON_AddObjectToObject(json, "pbrMetallicRoughness");
    cJSON_AddStringToObject(json, "name", m->name);
    cJSON_AddItemToObject(pbr, "baseColorFactor", float_array(m->color, 4));
    cJSON_AddNumberToObject(pbr, "metallicFactor", m->metallic);
    cJSON_AddNumberToObject(pbr, "roughnessFactor", m->roughness);
    add_map(pbr, "baseColorTexture", m, G3D_MAP_COLOR, image_map);
    add_map(pbr, "metallicRoughnessTexture", m, G3D_MAP_SURFACE, image_map);
    add_map(json, "normalTexture", m, G3D_MAP_NORMAL, image_map);
    add_map(json, "occlusionTexture", m, G3D_MAP_OCCLUSION, image_map);
    add_map(json, "emissiveTexture", m, G3D_MAP_EMISSIVE, image_map);
    if (m->emissive[0] + m->emissive[1] + m->emissive[2] > 0)
        cJSON_AddItemToObject(json, "emissiveFactor", float_array(m->emissive, 3));
    if (m->alpha != G3D_OPAQUE)
        cJSON_AddStringToObject(json, "alphaMode", m->alpha == G3D_MASK ? "MASK" : "BLEND");
    if (m->alpha == G3D_MASK)
        cJSON_AddNumberToObject(json, "alphaCutoff", m->alpha_cutoff);
    if (m->double_sided)
        cJSON_AddBoolToObject(json, "doubleSided", true);
    return json;
}

static int add_node(cJSON *nodes, cJSON *meshes, const char *name, cJSON *primitives)
{
    cJSON *mesh = cJSON_CreateObject(), *node = cJSON_CreateObject();
    cJSON_AddStringToObject(mesh, "name", name);
    cJSON_AddItemToObject(mesh, "primitives", primitives);
    cJSON_AddItemToArray(meshes, mesh);
    cJSON_AddStringToObject(node, "name", name);
    cJSON_AddNumberToObject(node, "mesh", cJSON_GetArraySize(meshes) - 1);
    cJSON_AddItemToArray(nodes, node);
    return cJSON_GetArraySize(nodes) - 1;
}

static bool moved_by_joints(const g3d_model *model)
{
    for (int p = 0; p < model->part_count; p++)
        for (int v = 0; v < model->parts[p].vertex_count; v++)
            if (model->parts[p].vertices[v].skin.weight[0])
                return true;
    return false;
}

/* Adds the skeleton as nodes and returns its first node, or -1 without one.
   `number` gets the place of each joint in the skin. */
static int write_skeleton(writer *w, const g3d_scene *scene, int root, cJSON *nodes, int *number)
{
    if (root < 0)
        return -1;
    int first = cJSON_GetArraySize(nodes), count = 0;
    cJSON *skins = cJSON_AddArrayToObject(w->root, "skins"), *skin = cJSON_CreateObject();
    cJSON_AddItemToArray(skins, skin);
    cJSON *joints = cJSON_AddArrayToObject(skin, "joints");
    float (*inverse)[16] = g3d_alloc((size_t)scene->joint_count, sizeof *inverse);
    for (int j = 0; j < scene->joint_count; j++) {
        const g3d_joint *joint = &scene->joints[j];
        if (!g3d_joint_is_under(scene, j, root))
            continue;
        g3d_vec3 at = joint->at;
        float s = w->packed ? w->unit : 1; /* packed positions are not in metres */
        const float bind[16] = { s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, -at.x, -at.y, -at.z, 1 };
        memcpy(inverse[count], bind, sizeof bind);
        if (j != root) {
            at = g3d_sub(at, scene->joints[joint->parent].at);
            cJSON *parent = cJSON_GetArrayItem(nodes, first + number[joint->parent]);
            cJSON *children = cJSON_GetObjectItem(parent, "children");
            children = children ? children : cJSON_AddArrayToObject(parent, "children");
            cJSON_AddItemToArray(children, cJSON_CreateNumber(first + count));
        }
        cJSON *node = cJSON_CreateObject();
        cJSON_AddStringToObject(node, "name", joint->name);
        cJSON_AddItemToObject(node, "translation", float_array(&at.x, 3));
        cJSON_AddItemToArray(nodes, node);
        cJSON_AddItemToArray(joints, cJSON_CreateNumber(first + count));
        number[j] = count++;
    }
    add_accessor(w, add_view(w, inverse, (size_t)count * sizeof *inverse, 0, 0), 0, 5126, count, "MAT4");
    cJSON_AddNumberToObject(skin, "inverseBindMatrices", last_accessor(w));
    cJSON_AddNumberToObject(skin, "skeleton", first);
    free(inverse);
    return first;
}

/* One channel: times, values and where they go. Returns the size of its data. */
static int write_track(writer *w, const g3d_track *track, g3d_vec3 rest, int node, cJSON *samplers, cJSON *channels)
{
    static const char *const paths[] = { "rotation", "translation", "scale" };
    int width = track->channel == G3D_TURN ? 4 : 3, before = w->size;
    float *times = g3d_alloc((size_t)track->count, sizeof *times), *values = g3d_alloc((size_t)track->count * 4, sizeof *values);
    for (int k = 0; k < track->count; k++) {
        times[k] = track->keys[k].time;
        for (int i = 0; i < width; i++)
            values[k * width + i] = track->keys[k].value[i] + (track->channel == G3D_MOVE ? g3d_axis(rest, i) : 0);
    }
    cJSON *sampler = cJSON_CreateObject(), *channel = cJSON_CreateObject();
    cJSON *input = add_accessor(w, add_view(w, times, (size_t)track->count * sizeof *times, 0, 0), 0, 5126, track->count, "SCALAR");
    cJSON_AddItemToObject(input, "min", float_array(times, 1));
    cJSON_AddItemToObject(input, "max", float_array(times + track->count - 1, 1));
    cJSON_AddNumberToObject(sampler, "input", last_accessor(w));
    add_accessor(w, add_view(w, values, (size_t)(track->count * width) * sizeof *values, 0, 0), 0, 5126, track->count,
                 width == 4 ? "VEC4" : "VEC3");
    cJSON_AddNumberToObject(sampler, "output", last_accessor(w));
    cJSON_AddStringToObject(sampler, "interpolation", "LINEAR");
    cJSON_AddItemToArray(samplers, sampler);
    cJSON_AddNumberToObject(channel, "sampler", cJSON_GetArraySize(samplers) - 1);
    cJSON *target = cJSON_AddObjectToObject(channel, "target");
    cJSON_AddNumberToObject(target, "node", node);
    cJSON_AddStringToObject(target, "path", paths[track->channel]);
    cJSON_AddItemToArray(channels, channel);
    free(times);
    free(values);
    return w->size - before;
}

/* Whether any chosen clip really moves a joint in this way. */
static bool channel_in_use(const g3d_scene *scene, const g3d_export *options, int joint, g3d_channel channel, float size)
{
    for (int c = 0; c < scene->clip_count; c++)
        for (int t = 0; options->clips[c] && t < scene->clips[c].track_count; t++) {
            const g3d_track *track = &scene->clips[c].tracks[t];
            if (track->joint == joint && track->channel == channel && !g3d_track_is_rest(track, size))
                return true;
        }
    return false;
}

/* `first` is the node of the first joint, and `number` the place of each after it. */
static void write_clips(writer *w, const g3d_scene *scene, const g3d_export *options, int root, int first, const int *number,
                        float size, cJSON *report)
{
    static const float rest_values[G3D_CHANNEL_COUNT][4] = { { 0, 0, 0, 1 }, { 0, 0, 0, 0 }, { 1, 1, 1, 0 } };
    cJSON *animations = cJSON_CreateArray(), *listed = cJSON_CreateArray();
    for (int c = 0; c < scene->clip_count; c++) {
        const g3d_clip *clip = &scene->clips[c];
        if (!options->clips[c])
            continue;
        cJSON *samplers = cJSON_CreateArray(), *channels = cJSON_CreateArray();
        int bytes = 0, keys = 0;
        float reached = 0;
        for (int j = 0; j < scene->joint_count; j++)
            for (int channel = 0; channel < G3D_CHANNEL_COUNT; channel++) {
                if (!g3d_joint_is_under(scene, j, root) || !channel_in_use(scene, options, j, (g3d_channel)channel, size))
                    continue;
                const g3d_track *track = NULL;
                for (int t = 0; t < clip->track_count; t++)
                    if (clip->tracks[t].joint == j && clip->tracks[t].channel == (g3d_channel)channel)
                        track = &clip->tracks[t];
                /* A joint that only other clips move is put back by this one, or
                   it would stay where the last clip left it. */
                g3d_clip still = { .length = clip->length };
                g3d_track out = { 0 };
                if (track)
                    out = g3d_track_reduce(track, size);
                if (!out.count) {
                    g3d_clip_key(&still, j, (g3d_channel)channel, 0, rest_values[channel]);
                    out = g3d_track_reduce(&still.tracks[0], size);
                }
                g3d_clip_free(&still);
                const g3d_joint *joint = &scene->joints[j];
                g3d_vec3 at = j == root ? joint->at : g3d_sub(joint->at, scene->joints[joint->parent].at);
                bytes += write_track(w, &out, at, first + number[j], samplers, channels);
                keys += out.count;
                reached = fmaxf(reached, out.keys[out.count - 1].time);
                free(out.keys);
            }
        if (!cJSON_GetArraySize(channels)) {
            cJSON_Delete(samplers);
            cJSON_Delete(channels);
            continue;
        }
        if (reached < clip->length * 0.999f && !channel_in_use(scene, options, root, G3D_SCALE, size)) {
            /* Nothing moves at the end: hold the root, so that the clip keeps
               its length. */
            g3d_clip hold = { .length = clip->length };
            g3d_clip_key(&hold, root, G3D_SCALE, 0, rest_values[G3D_SCALE]);
            g3d_clip_key(&hold, root, G3D_SCALE, clip->length, rest_values[G3D_SCALE]);
            bytes += write_track(w, &hold.tracks[0], g3d_v3(0, 0, 0), first + number[root], samplers, channels);
            keys += 2;
            g3d_clip_free(&hold);
        }
        cJSON *animation = cJSON_CreateObject(), *entry = cJSON_CreateObject();
        char name[G3D_NAME_MAX + 8];
        /* Godot repeats clips with this ending, and leaves it out of the name. */
        snprintf(name, sizeof name, "%s%s", clip->name, options->godot && clip->loop ? "-loop" : "");
        cJSON_AddStringToObject(animation, "name", name);
        cJSON_AddItemToObject(animation, "samplers", samplers);
        cJSON_AddItemToObject(animation, "channels", channels);
        cJSON_AddBoolToObject(cJSON_AddObjectToObject(animation, "extras"), "loop", clip->loop);
        cJSON_AddItemToArray(animations, animation);
        cJSON_AddStringToObject(entry, "name", clip->name);
        cJSON_AddNumberToObject(entry, "seconds", floor(clip->length * 1000 + 0.5) / 1000);
        cJSON_AddBoolToObject(entry, "loop", clip->loop);
        cJSON_AddNumberToObject(entry, "keys", keys);
        cJSON_AddNumberToObject(entry, "bytes", bytes);
        cJSON_AddItemToArray(listed, entry);
    }
    if (cJSON_GetArraySize(animations)) {
        cJSON_AddItemToObject(w->root, "animations", animations);
        cJSON_AddItemToObject(report, "clips", listed);
    } else {
        cJSON_Delete(animations);
        cJSON_Delete(listed);
    }
}

static cJSON *add_scene(cJSON *scenes, const char *name)
{
    cJSON *scene = cJSON_CreateObject();
    cJSON_AddStringToObject(scene, "name", name);
    cJSON_AddItemToArray(scenes, scene);
    return cJSON_AddArrayToObject(scene, "nodes");
}

static bool save_glb(writer *w, const char *path, cJSON *report)
{
    char *json = cJSON_PrintUnformatted(w->root);
    size_t length = strlen(json), padded = (length + 3) & ~(size_t)3, total = 12 + 8 + padded + 8 + (size_t)w->size;
    uint8_t *file = g3d_alloc(total, 1);
    const uint32_t header[5] = { 0x46546C67, 2, (uint32_t)total, (uint32_t)padded, 0x4E4F534A };
    const uint32_t chunk[2] = { (uint32_t)w->size, 0x004E4942 };
    memcpy(file, header, sizeof header);
    memset(file + 20, ' ', padded);
    memcpy(file + 20, json, length);
    memcpy(file + 20 + padded, chunk, sizeof chunk);
    memcpy(file + 28 + padded, w->data, (size_t)w->size);
    bool ok = !path || g3d_write_file(path, file, total);
    cJSON_AddNumberToObject(report, "file_bytes", (double)total);
    free(file);
    cJSON_free(json);
    return ok;
}

bool g3d_gltf_write(const g3d_scene *scene, const g3d_export *options, cJSON *report, cJSON *warnings)
{
    writer w = { .root = cJSON_CreateObject(), .packed = options->pack_meshes, .unit = 1e-6f };
    /* One scale for all versions, around the origin so that this stays put. */
    for (int i = 0; i < options->model_count; i++) {
        g3d_bounds b = g3d_model_bounds(&options->models[i]);
        for (int a = 0; a < 3; a++)
            w.unit = fmaxf(w.unit, fmaxf(fabsf(g3d_axis(b.min, a)), fabsf(g3d_axis(b.max, a))));
    }
    w.views = cJSON_CreateArray();
    w.accessors = cJSON_CreateArray();
    cJSON *asset = cJSON_AddObjectToObject(w.root, "asset");
    cJSON_AddStringToObject(asset, "version", "2.0");
    cJSON_AddStringToObject(asset, "generator", "g3d " G3D_VERSION);

    int *material_map = g3d_alloc((size_t)scene->material_count, sizeof *material_map);
    int *image_map = g3d_alloc((size_t)scene->image_count, sizeof *image_map);
    bool *used = g3d_alloc((size_t)scene->image_count, sizeof *used);
    for (int m = 0; m < scene->material_count; m++)
        material_map[m] = -1;
    int material_count = 0;
    for (int i = 0; i < options->model_count; i++)
        for (int p = 0; p < options->models[i].part_count; p++) {
            int m = options->models[i].parts[p].material;
            if (m < 0 || material_map[m] >= 0)
                continue;
            material_map[m] = material_count++;
            for (int k = 0; k < G3D_MAP_COUNT; k++)
                if (scene->materials[m].maps[k] >= 0)
                    used[scene->materials[m].maps[k]] = true;
        }
    bool ok = write_images(&w, scene, options, used, image_map, report, warnings);

    if (ok) {
        if (material_count) {
            cJSON *materials = cJSON_AddArrayToObject(w.root, "materials");
            for (int slot = 0; slot < material_count; slot++)
                for (int m = 0; m < scene->material_count; m++)
                    if (material_map[m] == slot)
                        cJSON_AddItemToArray(materials, material_json(&scene->materials[m], image_map));
        }
        cJSON *meshes = cJSON_AddArrayToObject(w.root, "meshes"), *nodes = cJSON_AddArrayToObject(w.root, "nodes");
        cJSON_AddNumberToObject(w.root, "scene", 0);
        cJSON *scenes = cJSON_AddArrayToObject(w.root, "scenes");
        cJSON *main_scene = add_scene(scenes, options->name);
        bool extras = options->model_count > 1 || options->collision_count;
        cJSON *all = !extras ? NULL : options->godot || !options->model_count ? main_scene : add_scene(scenes, "all_parts");
        int root = -1, *number = g3d_alloc((size_t)scene->joint_count + 1, sizeof *number);
        for (int i = 0; i < options->model_count; i++)
            if (moved_by_joints(&options->models[i]))
                root = options->root;
        cJSON *lods = cJSON_CreateArray();
        for (int i = 0; i < options->model_count; i++) {
            char name[G3D_NAME_MAX + 24];
            snprintf(name, sizeof name, i ? "%s_LOD%d" : "%s", options->name, i);
            bool skinned = root >= 0 && moved_by_joints(&options->models[i]);
            cJSON *primitives = cJSON_CreateArray();
            for (int j = 0, n = 0; j < scene->joint_count; j++)
                number[j] = g3d_joint_is_under(scene, j, root) ? n++ : 0;
            for (int p = 0; p < options->models[i].part_count; p++)
                cJSON_AddItemToArray(primitives, part_primitive(&w, &options->models[i].parts[p], material_map, skinned ? number : NULL));
            int node = add_node(nodes, meshes, name, primitives);
            if (skinned)
                cJSON_AddNumberToObject(cJSON_GetArrayItem(nodes, node), "skin", 0);
            else if (w.packed)
                cJSON_AddItemToObject(cJSON_GetArrayItem(nodes, node), "scale", float_array((float[3]){ w.unit, w.unit, w.unit }, 3));
            if (!i)
                cJSON_AddItemToArray(main_scene, cJSON_CreateNumber(node));
            if (all && (i || all != main_scene))
                cJSON_AddItemToArray(all, cJSON_CreateNumber(node));
            if (i)
                cJSON_AddItemToArray(lods, cJSON_CreateNumber(node));
        }
        if (options->model_count > 1) {
            cJSON *node = cJSON_GetArrayItem(nodes, 0);
            cJSON *lod = cJSON_AddObjectToObject(cJSON_AddObjectToObject(node, "extensions"), "MSFT_lod");
            cJSON_AddItemToObject(lod, "ids", lods);
            cJSON *coverage = cJSON_AddArrayToObject(cJSON_AddObjectToObject(node, "extras"), "MSFT_screencoverage");
            static const double shares[G3D_MAX_LODS + 1] = { 0.5, 0.2, 0.08, 0.04, 0.02 };
            for (int i = 0; i < options->model_count - 1; i++)
                cJSON_AddItemToArray(coverage, cJSON_CreateNumber(shares[i]));
            cJSON_AddItemToArray(coverage, cJSON_CreateNumber(0.01));
            use_extension(&w, "MSFT_lod", false);
        } else {
            cJSON_Delete(lods);
        }
        for (int i = 0; i < options->collision_count; i++) {
            char name[G3D_NAME_MAX + 48];
            char suffix[16] = "";
            if (i)
                snprintf(suffix, sizeof suffix, "_%d", i + 1);
            snprintf(name, sizeof name, "%s_collision%s%s", options->name, suffix, options->godot ? "-convcolonly" : "");
            cJSON *primitives = cJSON_CreateArray();
            cJSON_AddItemToArray(primitives, collision_primitive(&w, &options->collisions[i]));
            cJSON_AddItemToArray(all, cJSON_CreateNumber(add_node(nodes, meshes, name, primitives)));
        }
        int skeleton = write_skeleton(&w, scene, root, nodes, number);
        if (skeleton >= 0)
            cJSON_AddItemToArray(main_scene, cJSON_CreateNumber(skeleton));
        if (skeleton >= 0 && all && all != main_scene)
            cJSON_AddItemToArray(all, cJSON_CreateNumber(skeleton));
        if (skeleton >= 0 && options->clips) {
            g3d_bounds bounds = g3d_model_bounds(&options->models[0]);
            g3d_vec3 size = g3d_sub(bounds.max, bounds.min);
            write_clips(&w, scene, options, root, skeleton, number, fmaxf(size.x, fmaxf(size.y, size.z)), report);
        }
        free(number);
        cJSON *buffer = cJSON_CreateObject();
        cJSON_AddNumberToObject(buffer, "byteLength", w.size);
        cJSON *buffers = cJSON_AddArrayToObject(w.root, "buffers");
        cJSON_AddItemToArray(buffers, buffer);
        if (w.plain) {
            cJSON *imaginary = cJSON_CreateObject();
            cJSON_AddNumberToObject(imaginary, "byteLength", w.plain);
            cJSON *extension = cJSON_AddObjectToObject(cJSON_AddObjectToObject(imaginary, "extensions"), "EXT_meshopt_compression");
            cJSON_AddBoolToObject(extension, "fallback", true);
            cJSON_AddItemToArray(buffers, imaginary);
            use_extension(&w, "EXT_meshopt_compression", true);
        }
        if (w.quantized)
            use_extension(&w, "KHR_mesh_quantization", true);
    }
    cJSON_AddItemToObject(w.root, "bufferViews", w.views);
    cJSON_AddItemToObject(w.root, "accessors", w.accessors);
    ok = ok && save_glb(&w, options->path, report);
    cJSON_Delete(w.root);
    free(w.data);
    free(material_map);
    free(image_map);
    free(used);
    return ok;
}

/* ---- Reading ---- */

typedef struct { bool confined; size_t folder_length; } read_context;

static cgltf_result read_file(const cgltf_memory_options *memory, const cgltf_file_options *file, const char *path,
                              cgltf_size *size, void **data)
{
    (void)memory;
    const read_context *context = file->user_data;
    if (context->confined && !g3d_path_is_inside(path + context->folder_length))
        return cgltf_result_io_error;
    size_t length;
    uint8_t *bytes;
    if (!g3d_read_file(path, &bytes, &length))
        return cgltf_result_file_not_found;
    if (*size && length < *size) {
        free(bytes);
        return cgltf_result_data_too_short;
    }
    *size = length;
    *data = bytes;
    return cgltf_result_success;
}

static void release_file(const cgltf_memory_options *memory, const cgltf_file_options *file, void *data)
{
    (void)memory, (void)file;
    free(data);
}

static void unique_name(const g3d_scene *scene, int (*find)(const g3d_scene *, const char *), const char *wanted,
                        const char *fallback, char out[G3D_NAME_MAX])
{
    snprintf(out, G3D_NAME_MAX, "%.50s", wanted && *wanted ? wanted : fallback);
    char base[G3D_NAME_MAX];
    snprintf(base, sizeof base, "%s", out);
    for (int i = 2; find(scene, out) >= 0; i++)
        snprintf(out, G3D_NAME_MAX, "%.50s_%d", base, i);
}

static bool read_image(g3d_scene *scene, const cgltf_options *options, const char *folder, const cgltf_image *image,
                       int *index)
{
    char name[G3D_NAME_MAX];
    unique_name(scene, g3d_scene_find_image, image->name, "image", name);
    uint8_t *owned = NULL;
    const uint8_t *data = NULL;
    size_t size = 0;
    if (image->buffer_view) {
        data = cgltf_buffer_view_data(image->buffer_view);
        size = image->buffer_view->size;
    } else if (image->uri && !strncmp(image->uri, "data:", 5)) {
        const char *comma = strstr(image->uri, ";base64,");
        void *decoded = NULL;
        if (comma) {
            comma += 8;
            size = strlen(comma);
            while (size && comma[size - 1] == '=')
                size--;
            size = size * 3 / 4;
            if (cgltf_load_buffer_base64(options, size, comma, &decoded) == cgltf_result_success)
                data = owned = decoded;
        }
    } else if (image->uri) {
        char *path = g3d_alloc(strlen(folder) + strlen(image->uri) + 1, 1);
        strcpy(path, folder);
        strcat(path, image->uri);
        cgltf_decode_uri(path + strlen(folder));
        void *bytes = NULL;
        if (read_file(NULL, &options->file, path, &size, &bytes) == cgltf_result_success)
            data = owned = bytes;
        free(path);
    }
    if (!data)
        return g3d_fail("cannot read texture '%s'", image->uri && strncmp(image->uri, "data:", 5) ? image->uri : name);
    g3d_image *decoded;
    bool ok = g3d_image_decode(data, size, name, &decoded);
    free(owned);
    if (ok)
        *index = g3d_scene_add_image(scene, decoded);
    return ok;
}

static int image_index(const cgltf_data *data, const cgltf_texture_view *view, const int *images, cJSON *warnings)
{
    if (!view->texture)
        return -1;
    const cgltf_image *image = view->texture->basisu_image ? view->texture->basisu_image : view->texture->image;
    if (!image)
        return -1;
    if (view->has_transform)
        warn(warnings, "a texture offset or scale (KHR_texture_transform) was ignored");
    if (view->texcoord)
        warn(warnings, "a texture uses a second UV set; the first one is used instead");
    return images[image - data->images];
}

static void read_material(g3d_scene *scene, const cgltf_data *data, const cgltf_material *source, const int *images,
                          int *index, cJSON *warnings)
{
    char name[G3D_NAME_MAX];
    unique_name(scene, g3d_scene_find_material, source->name, "material", name);
    g3d_material m = g3d_material_default(name);
    m.metallic = m.roughness = 1;
    if (source->has_pbr_metallic_roughness) {
        const cgltf_pbr_metallic_roughness *pbr = &source->pbr_metallic_roughness;
        memcpy(m.color, pbr->base_color_factor, sizeof m.color);
        m.metallic = pbr->metallic_factor;
        m.roughness = pbr->roughness_factor;
        m.maps[G3D_MAP_COLOR] = image_index(data, &pbr->base_color_texture, images, warnings);
        m.maps[G3D_MAP_SURFACE] = image_index(data, &pbr->metallic_roughness_texture, images, warnings);
    } else if (source->has_pbr_specular_glossiness) {
        warn(warnings, "material '%s' uses the old specular-glossiness model, which is not supported", name);
    }
    m.maps[G3D_MAP_NORMAL] = image_index(data, &source->normal_texture, images, warnings);
    m.maps[G3D_MAP_OCCLUSION] = image_index(data, &source->occlusion_texture, images, warnings);
    m.maps[G3D_MAP_EMISSIVE] = image_index(data, &source->emissive_texture, images, warnings);
    memcpy(m.emissive, source->emissive_factor, sizeof m.emissive);
    m.alpha = source->alpha_mode == cgltf_alpha_mode_mask    ? G3D_MASK
              : source->alpha_mode == cgltf_alpha_mode_blend ? G3D_BLEND
                                                             : G3D_OPAQUE;
    m.alpha_cutoff = source->alpha_cutoff;
    m.double_sided = source->double_sided;
    *index = g3d_scene_add_material(scene, m);
}

static g3d_vec3 transform_point(const float *m, g3d_vec3 p)
{
    return g3d_v3(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                  m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]);
}

/* Moves skinned vertices to where the skeleton holds them at rest. */
static g3d_vec3 rest_position(const cgltf_skin *skin, const cgltf_accessor *joints, const cgltf_accessor *weights,
                              size_t vertex, g3d_vec3 p)
{
    cgltf_uint joint[4] = { 0 };
    float weight[4] = { 0 }, total = 0;
    cgltf_accessor_read_uint(joints, vertex, joint, 4);
    cgltf_accessor_read_float(weights, vertex, weight, 4);
    g3d_vec3 sum = { 0, 0, 0 };
    for (int i = 0; i < 4; i++) {
        if (weight[i] <= 0 || joint[i] >= skin->joints_count)
            continue;
        float inverse[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, world[16];
        if (skin->inverse_bind_matrices)
            cgltf_accessor_read_float(skin->inverse_bind_matrices, joint[i], inverse, 16);
        cgltf_node_transform_world(skin->joints[joint[i]], world);
        sum = g3d_add(sum, g3d_mul(transform_point(world, transform_point(inverse, p)), weight[i]));
        total += weight[i];
    }
    return total > 0 ? g3d_mul(sum, 1 / total) : p;
}

/* Adds a joint after its parents. `joints` has the place of each node in the
   scene's list plus one, 0 if it is not a joint, or -1 if it still has to be
   added. */
static bool read_joint(g3d_scene *scene, const cgltf_data *data, const cgltf_node *node, int *joints)
{
    int *place = &joints[node - data->nodes], above = -1;
    if (*place >= 0)
        return true;
    for (const cgltf_node *up = node->parent; up && above < 0; up = up->parent) {
        if (joints[up - data->nodes] && !read_joint(scene, data, up, joints))
            return false;
        above = joints[up - data->nodes] - 1;
    }
    float world[16];
    cgltf_node_transform_world(node, world);
    g3d_joint joint = { .parent = above, .at = { world[12], world[13], world[14] }, .bone = true };
    if (!isfinite(g3d_dot(joint.at, joint.at)))
        return g3d_fail("the model has joint positions that are not valid numbers");
    unique_name(scene, g3d_scene_find_joint, node->name, "joint", joint.name);
    *place = g3d_scene_add_joint(scene, joint) + 1;
    return *place > 0;
}

/* ---- Reading clips ---- */

static g3d_quat node_turn(const cgltf_node *node)
{
    g3d_quat q = { 0, 0, 0, 1 };
    if (node->has_rotation) {
        q.x = node->rotation[0], q.y = node->rotation[1], q.z = node->rotation[2], q.w = node->rotation[3];
    } else if (node->has_matrix) {
        const float *m = node->matrix;
        g3d_vec3 x = g3d_normalize(g3d_v3(m[0], m[1], m[2])), y = g3d_normalize(g3d_v3(m[4], m[5], m[6]));
        g3d_quat first = g3d_quat_between(g3d_v3(1, 0, 0), x);
        q = g3d_quat_mul(g3d_quat_between(g3d_quat_rotate(first, g3d_v3(0, 1, 0)), y), first);
    }
    return g3d_quat_normalize(q);
}

/* How far a node is turned at rest, seen from outside the model. */
static g3d_quat world_turn(const cgltf_node *node)
{
    g3d_quat q = { 0, 0, 0, 1 };
    for (; node; node = node->parent)
        q = g3d_quat_mul(node_turn(node), q);
    return q;
}

/* Our joints are not turned at rest, so what a file says in the axes of a node
   is changed to the axes of the scene. */
typedef struct {
    g3d_channel channel;
    g3d_quat before, after; /* put around a turn */
    float above[16];        /* the parent's transform */
    g3d_vec3 rest, axes[3];
    float scale[3];
} rest_frame;

static rest_frame rest_of(const cgltf_node *node, g3d_channel channel)
{
    rest_frame f = { .channel = channel, .above = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 } };
    g3d_quat whole = world_turn(node);
    f.before = world_turn(node->parent);
    f.after = g3d_quat_inverse(whole);
    if (node->parent)
        cgltf_node_transform_world(node->parent, f.above);
    f.rest = node->has_matrix ? g3d_v3(node->matrix[12], node->matrix[13], node->matrix[14])
                              : g3d_v3(node->translation[0], node->translation[1], node->translation[2]);
    for (int i = 0; i < 3; i++) {
        f.axes[i] = g3d_quat_rotate(whole, g3d_v3(i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f));
        f.scale[i] = node->has_scale && fabsf(node->scale[i]) > 1e-6f ? node->scale[i] : 1;
    }
    return f;
}

static void rest_key(const rest_frame *f, const float *value, float *out)
{
    if (f->channel == G3D_TURN) {
        g3d_quat q = { value[0], value[1], value[2], value[3] };
        q = g3d_quat_mul(f->before, g3d_quat_mul(g3d_quat_normalize(q), f->after));
        memcpy(out, &q, sizeof q);
    } else if (f->channel == G3D_MOVE) {
        g3d_vec3 to = transform_point(f->above, g3d_v3(value[0], value[1], value[2])), from = transform_point(f->above, f->rest);
        to = g3d_sub(to, from);
        memcpy(out, &to, sizeof to);
    } else {
        for (int i = 0; i < 3; i++) {
            out[i] = 0;
            for (int k = 0; k < 3; k++) {
                float part = g3d_axis(f->axes[k], i);
                out[i] += part * part * value[k] / f->scale[k];
            }
        }
    }
}

static bool channel_of(const cgltf_animation_channel *source, g3d_channel *out)
{
    *out = source->target_path == cgltf_animation_path_type_rotation      ? G3D_TURN
           : source->target_path == cgltf_animation_path_type_translation ? G3D_MOVE
                                                                          : G3D_SCALE;
    return source->target_node && (*out != G3D_SCALE || source->target_path == cgltf_animation_path_type_scale);
}

enum { MAX_FILE_KEYS = 2000000 };

/* Curves become short straight pieces, and steps become very steep ones. */
static bool read_channel(const cgltf_animation_channel *source, int joint, g3d_clip *clip, int *budget)
{
    const cgltf_animation_sampler *sampler = source->sampler;
    g3d_channel channel;
    channel_of(source, &channel);
    size_t width = channel == G3D_TURN ? 4 : 3, count = sampler->input->count;
    bool cubic = sampler->interpolation == cgltf_interpolation_type_cubic_spline;
    bool step = sampler->interpolation == cgltf_interpolation_type_step;
    if (!count || sampler->output->count < count * (cubic ? 3 : 1) || cgltf_num_components(sampler->output->type) != width ||
        sampler->input->type != cgltf_type_scalar)
        return g3d_fail("the animation has damaged data");
    g3d_clip_drop_track(clip, joint, channel);
    rest_frame frame = rest_of(source->target_node, channel);
    float last = -1, before[12] = { 0 };
    for (size_t k = 0; k < count; k++) {
        float time = 0, values[12] = { 0 }, out[4]; /* incoming slope, value and outgoing slope */
        if (--*budget < 0)
            return g3d_fail("the animation has more than %d keys", MAX_FILE_KEYS);
        cgltf_accessor_read_float(sampler->input, k, &time, 1);
        for (size_t i = 0; i < (cubic ? 3U : 1U); i++)
            cgltf_accessor_read_float(sampler->output, cubic ? 3 * k + i : k, values + (cubic ? i : 1) * width, width);
        bool valid = time >= 0 && time <= 3600 && time > last;
        for (size_t i = 0; i < 3 * width; i++)
            valid = valid && fabsf(values[i]) < 1e6f;
        if (!valid)
            return g3d_fail("the animation has keys that are not in order, or not valid numbers");
        if (k && step && time - last > 2e-4f) {
            rest_key(&frame, before + width, out);
            g3d_clip_key(clip, joint, channel, time - 1e-4f, out);
        }
        int pieces = k && cubic ? (int)ceilf((time - last) * G3D_FRAMES_PER_SECOND) : 1;
        *budget -= pieces - 1;
        for (int p = 1; p < pieces && *budget >= 0; p++) {
            float t = (float)p / (float)pieces, t2 = t * t, t3 = t2 * t, span = time - last, mixed[4] = { 0 };
            for (size_t i = 0; i < width; i++)
                mixed[i] = (2 * t3 - 3 * t2 + 1) * before[width + i] + span * (t3 - 2 * t2 + t) * before[2 * width + i] +
                           (3 * t2 - 2 * t3) * values[width + i] + span * (t3 - t2) * values[i];
            rest_key(&frame, mixed, out);
            g3d_clip_key(clip, joint, channel, last + span * t, out);
        }
        rest_key(&frame, values + width, out);
        g3d_clip_key(clip, joint, channel, time, out);
        memcpy(before, values, sizeof before);
        last = time;
    }
    clip->length = fmaxf(clip->length, last);
    return true;
}

/* Clips on the joints that were read. */
static bool read_clips(g3d_scene *scene, const cgltf_data *data, const int *joints, cJSON *warnings)
{
    int budget = MAX_FILE_KEYS;
    for (size_t a = 0; a < data->animations_count; a++) {
        const cgltf_animation *source = &data->animations[a];
        char name[G3D_NAME_MAX];
        snprintf(name, sizeof name, "%.50s", source->name && *source->name ? source->name : "clip");
        size_t length = strlen(name);
        bool marked = length > 5 && !strcmp(name + length - 5, "-loop");
        if (marked)
            name[length - 5] = 0;
        g3d_clip clip = { .length = 0 };
        unique_name(scene, g3d_scene_find_clip, name, "clip", clip.name);
        for (size_t i = 0; i < source->channels_count; i++) {
            const cgltf_animation_channel *channel = &source->channels[i];
            g3d_channel kind;
            if (channel->target_path == cgltf_animation_path_type_weights)
                warn(warnings, "animated morph targets were not kept");
            if (!channel_of(channel, &kind))
                continue;
            int joint = joints[channel->target_node - data->nodes] - 1;
            if (joint >= 0 && !read_channel(channel, joint, &clip, &budget)) {
                g3d_clip_free(&clip);
                return false;
            }
        }
        if (!clip.track_count) {
            g3d_clip_free(&clip);
            continue;
        }
        clip.length = fmaxf(clip.length, 1e-3f);
        /* The format has no way to say that a clip repeats. */
        const char *extras = source->extras.data;
        cJSON *own = extras ? cJSON_Parse(extras) : NULL;
        const cJSON *loop = cJSON_GetObjectItemCaseSensitive(own, "loop");
        float reach = 0;
        for (int j = 0; j < scene->joint_count; j++)
            if (scene->joints[j].parent >= 0)
                reach = fmaxf(reach, g3d_length(g3d_sub(scene->joints[j].at, scene->joints[scene->joints[j].parent].at)));
        clip.loop = marked || (cJSON_IsBool(loop) ? cJSON_IsTrue(loop) : g3d_clip_jump(scene, &clip) < 0.02f * reach);
        cJSON_Delete(own);
        g3d_scene_put_clip(scene, clip);
    }
    return true;
}

/* The first joint of a skin. Its joints may have come without a common one. */
static bool skin_root(g3d_scene *scene, const cgltf_data *data, const cgltf_skin *skin, int *joints, int *out)
{
    if (skin->joints_count > G3D_MAX_JOINTS)
        return g3d_fail("the model has more than %d joints", G3D_MAX_JOINTS);
    *out = -1;
    for (size_t i = 0; i < skin->joints_count; i++) {
        if (!read_joint(scene, data, skin->joints[i], joints))
            return false;
        int root = joints[skin->joints[i] - data->nodes] - 1;
        while (scene->joints[root].parent >= 0)
            root = scene->joints[root].parent;
        if (*out >= 0 && root != *out)
            return g3d_fail("the skeleton of '%s' has joints without a common parent; give it one root joint before importing",
                            skin->name ? skin->name : "the model");
        *out = root;
    }
    return true;
}

static g3d_skin read_weights(const cgltf_data *data, const cgltf_skin *skin, const cgltf_accessor *joints,
                             const cgltf_accessor *weights, size_t vertex, const int *places)
{
    cgltf_uint joint[4] = { 0 };
    float weight[4] = { 0 }, total = 0;
    g3d_skin out = { { 0 }, { 0 } };
    cgltf_accessor_read_uint(joints, vertex, joint, 4);
    cgltf_accessor_read_float(weights, vertex, weight, 4);
    for (int i = 0; i < 4; i++) {
        weight[i] = joint[i] < skin->joints_count && weight[i] > 0 && weight[i] < 1e6f ? weight[i] : 0;
        total += weight[i];
    }
    int left = 255;
    for (int k = 3; k >= 0 && total > 0; k--) { /* weakest first, so that the strongest takes what is left */
        int best = -1;
        for (int i = 0; i < 4; i++)
            if (weight[i] >= 0 && (best < 0 || weight[i] < weight[best]))
                best = i;
        int share = k ? (int)(255 * weight[best] / total + 0.25f) : left;
        out.weight[k] = (uint8_t)share;
        out.joint[k] = share ? (uint8_t)(places[skin->joints[joint[best]] - data->nodes] - 1) : 0;
        left -= share;
        weight[best] = -1;
    }
    return out;
}

static bool read_node(g3d_scene *scene, const cgltf_data *data, const cgltf_node *node, const int *materials, int *joint_places,
                      cJSON *objects, cJSON *warnings)
{
    int root = -1;
    if (node->skin && !skin_root(scene, data, node->skin, joint_places, &root))
        return false;
    /* A mesh on a moving node follows it as a whole. */
    int follows = -1;
    for (const cgltf_node *up = node; up && !node->skin && follows < 0; up = up->parent) {
        if (joint_places[up - data->nodes] && !read_joint(scene, data, up, joint_places))
            return false;
        follows = joint_places[up - data->nodes] - 1;
    }
    for (int up = follows; up >= 0; up = scene->joints[up].parent)
        root = up;
    float world[16];
    cgltf_node_transform_world(node, world);
    g3d_mesh mesh = g3d_mesh_new();
    bool smooth = false;
    for (size_t i = 0; i < node->mesh->primitives_count; i++) {
        const cgltf_primitive *primitive = &node->mesh->primitives[i];
        const cgltf_accessor *position = cgltf_find_accessor(primitive, cgltf_attribute_type_position, 0);
        const cgltf_accessor *uv = cgltf_find_accessor(primitive, cgltf_attribute_type_texcoord, 0);
        const cgltf_accessor *joints = cgltf_find_accessor(primitive, cgltf_attribute_type_joints, 0);
        const cgltf_accessor *weights = cgltf_find_accessor(primitive, cgltf_attribute_type_weights, 0);
        smooth = smooth || cgltf_find_accessor(primitive, cgltf_attribute_type_normal, 0);
        if (primitive->has_draco_mesh_compression) {
            g3d_mesh_free(&mesh);
            return g3d_fail("the model uses Draco compression, which is not supported; export it without compression");
        }
        if (primitive->type != cgltf_primitive_type_triangles || !position) {
            warn(warnings, "points, lines and triangle strips were skipped");
            continue;
        }
        if (cgltf_find_accessor(primitive, cgltf_attribute_type_color, 0))
            warn(warnings, "vertex colors were not kept");
        if (primitive->targets_count)
            warn(warnings, "morph targets were not kept");
        size_t count = primitive->indices ? primitive->indices->count : position->count;
        if (position->count > INT_MAX / 8 || (size_t)mesh.face_count + count / 3 > G3D_MAX_FACES) {
            g3d_mesh_free(&mesh);
            return g3d_fail("the model has more than %d triangles; reduce it before importing", G3D_MAX_FACES);
        }
        if (cgltf_find_accessor(primitive, cgltf_attribute_type_joints, 1))
            warn(warnings, "only the first 4 joints of each vertex were kept");
        int base = mesh.vert_count;
        for (size_t v = 0; v < position->count; v++) {
            g3d_vec3 p = { 0, 0, 0 };
            cgltf_accessor_read_float(position, v, &p.x, 3);
            p = node->skin && joints && weights ? rest_position(node->skin, joints, weights, v, p)
                                                : transform_point(world, p);
            int at = g3d_mesh_vertex(&mesh, p);
            if (node->skin && joints && weights) {
                g3d_mesh_need_skin(&mesh);
                mesh.skin[at] = read_weights(data, node->skin, joints, weights, v, joint_places);
            } else if (follows >= 0) {
                g3d_mesh_need_skin(&mesh);
                mesh.skin[at].joint[0] = (uint8_t)follows;
                mesh.skin[at].weight[0] = 255;
            }
        }
        g3d_face like = { .material = primitive->material ? materials[primitive->material - data->materials] : -1,
                          .strip = -1 };
        for (size_t t = 0; t + 2 < count; t += 3) {
            int corner[3];
            for (size_t k = 0; k < 3; k++) {
                size_t v = primitive->indices ? cgltf_accessor_read_index(primitive->indices, t + k) : t + k;
                corner[k] = base + (int)(v < position->count ? v : 0);
            }
            int face = g3d_mesh_face(&mesh, corner, 3, &like);
            for (int k = 0; uv && face >= 0 && k < 3; k++) {
                g3d_corner *c = &mesh.corners[mesh.faces[face].first + k];
                cgltf_accessor_read_float(uv, (size_t)(c->vertex - base), &c->uv.x, 2);
            }
        }
        mesh.uv_valid = mesh.uv_valid || uv;
    }
    if (!mesh.face_count) {
        g3d_mesh_free(&mesh);
        return true;
    }
    if (mesh.uv_valid)
        mesh.uv_method = G3D_UV_IMPORTED;
    for (int v = 0; v < mesh.vert_count; v++)
        if (!isfinite(g3d_dot(mesh.verts[v], mesh.verts[v]))) {
            g3d_mesh_free(&mesh);
            return g3d_fail("the model has vertex positions that are not valid numbers");
        }

    /* Join vertices that were split for texture or shading seams. */
    unsigned *remap = g3d_alloc((size_t)mesh.vert_count, sizeof *remap);
    meshopt_generateVertexRemapCustom(remap, NULL, (size_t)mesh.vert_count, &mesh.verts->x, (size_t)mesh.vert_count,
                                      sizeof *mesh.verts, NULL, NULL);
    meshopt_remapVertexBuffer(mesh.verts, mesh.verts, (size_t)mesh.vert_count, sizeof *mesh.verts, remap);
    if (mesh.skin)
        meshopt_remapVertexBuffer(mesh.skin, mesh.skin, (size_t)mesh.vert_count, sizeof *mesh.skin, remap);
    for (int c = 0; c < mesh.corner_count; c++)
        mesh.corners[c].vertex = (int)remap[mesh.corners[c].vertex];
    free(remap);
    int kept = 0;
    for (int f = 0; f < mesh.face_count; f++) {
        const g3d_corner *c = mesh.corners + mesh.faces[f].first;
        if (c[0].vertex != c[1].vertex && c[1].vertex != c[2].vertex && c[2].vertex != c[0].vertex)
            mesh.faces[kept++] = mesh.faces[f];
    }
    mesh.face_count = kept;
    g3d_mesh_remove_unused(&mesh);
    const float *m = world;
    float determinant = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) +
                        m[8] * (m[1] * m[6] - m[5] * m[2]);
    if (determinant < 0 && !node->skin)
        g3d_mesh_flip(&mesh);
    mesh.smooth_angle = smooth ? 60.0f : 0.0f; /* glTF: no normals means flat */

    char name[G3D_NAME_MAX];
    unique_name(scene, g3d_scene_find_object, node->name ? node->name : node->mesh->name, "model", name);
    g3d_scene_add_object(scene, name, mesh)->root = root;
    cJSON_AddItemToArray(objects, cJSON_CreateString(name));
    return true;
}

static bool in_scene(const cgltf_node *node, const cgltf_scene *scene)
{
    while (node->parent)
        node = node->parent;
    for (size_t i = 0; i < scene->nodes_count; i++)
        if (scene->nodes[i] == node)
            return true;
    return false;
}

static bool read_scene(g3d_scene *scene, const cgltf_options *options, const cgltf_data *data, const char *folder,
                       cJSON *objects, cJSON *warnings)
{
    bool ok = true;
    int *images = g3d_alloc(data->images_count, sizeof *images);
    int *materials = g3d_alloc(data->materials_count, sizeof *materials);
    int *joints = g3d_alloc(data->nodes_count, sizeof *joints);
    for (size_t i = 0; i < data->skins_count; i++)
        for (size_t k = 0; k < data->skins[i].joints_count; k++)
            joints[data->skins[i].joints[k] - data->nodes] = -1;
    for (size_t i = 0; i < data->animations_count; i++)
        for (size_t k = 0; k < data->animations[i].channels_count; k++) {
            g3d_channel ignored;
            if (channel_of(&data->animations[i].channels[k], &ignored))
                joints[data->animations[i].channels[k].target_node - data->nodes] = -1;
        }
    for (size_t i = 0; ok && i < data->images_count; i++)
        ok = read_image(scene, options, folder, &data->images[i], &images[i]);
    for (size_t i = 0; ok && i < data->materials_count; i++)
        read_material(scene, data, &data->materials[i], images, &materials[i], warnings);
    const cgltf_scene *shown = data->scene ? data->scene : data->scenes_count ? data->scenes : NULL;
    for (size_t i = 0; ok && i < data->nodes_count; i++)
        if (data->nodes[i].mesh && (!shown || in_scene(&data->nodes[i], shown)))
            ok = read_node(scene, data, &data->nodes[i], materials, joints, objects, warnings);
    ok = ok && read_clips(scene, data, joints, warnings);
    free(joints);
    free(images);
    free(materials);
    return ok && (cJSON_GetArraySize(objects) || g3d_fail("the file has no triangle meshes"));
}

/* Validation has checked sizes and strides. */
static bool unpack_view(cgltf_buffer_view *view)
{
    const cgltf_meshopt_compression *c = &view->meshopt_compression;
    if (!c->buffer->data || c->size > c->buffer->size || c->offset > c->buffer->size - c->size || c->stride == 0 || c->count > (512U << 20) / c->stride)
        return false;
    const uint8_t *source = (const uint8_t *)c->buffer->data + c->offset;
    void *out = g3d_alloc(c->count + 1, c->stride);
    view->data = out; /* freed with the rest of the file */
    int failed = c->mode == cgltf_meshopt_compression_mode_attributes ? meshopt_decodeVertexBuffer(out, c->count, c->stride, source, c->size)
                 : c->mode == cgltf_meshopt_compression_mode_triangles ? meshopt_decodeIndexBuffer(out, c->count, c->stride, source, c->size)
                                                                       : meshopt_decodeIndexSequence(out, c->count, c->stride, source, c->size);
    if (failed)
        return false;
    if (c->filter == cgltf_meshopt_compression_filter_octahedral)
        meshopt_decodeFilterOct(out, c->count, c->stride);
    else if (c->filter == cgltf_meshopt_compression_filter_quaternion)
        meshopt_decodeFilterQuat(out, c->count, c->stride);
    else if (c->filter == cgltf_meshopt_compression_filter_exponential)
        meshopt_decodeFilterExp(out, c->count, c->stride);
    return true;
}

bool g3d_gltf_read(g3d_scene *scene, const char *path, bool confined, cJSON *objects, cJSON *warnings)
{
    uint8_t *file;
    size_t size;
    if (!g3d_read_file(path, &file, &size))
        return false;
    const char *slash = strrchr(path, '/'), *back = strrchr(path, '\\');
    slash = back > slash ? back : slash;
    size_t folder_length = slash ? (size_t)(slash + 1 - path) : 0;
    char *folder = g3d_alloc(folder_length + 1, 1);
    memcpy(folder, path, folder_length);

    read_context context = { confined, folder_length };
    cgltf_options options = { 0 };
    options.file.read = read_file;
    options.file.release = release_file;
    options.file.user_data = &context;
    cgltf_data *data = NULL;
    bool ok = cgltf_parse(&options, file, size, &data) == cgltf_result_success ||
              g3d_fail("'%s' is not a valid glTF or GLB file", path);
    ok = ok && (cgltf_load_buffers(&options, data, path) == cgltf_result_success ||
                g3d_fail("cannot read the data files that '%s' refers to", path));
    for (size_t i = 0; ok && i < data->accessors_count; i++) {
        /* The standard demands this, and some processors crash without it. */
        const cgltf_accessor *a = &data->accessors[i];
        size_t start = a->offset + (a->buffer_view ? a->buffer_view->offset : 0), unit = cgltf_component_size(a->component_type);
        ok = (unit && start % unit == 0 && a->stride % unit == 0) || g3d_fail("'%s' has damaged mesh data", path);
    }
    ok = ok && (cgltf_validate(data) == cgltf_result_success || g3d_fail("'%s' has damaged mesh data", path));
    for (size_t i = 0; ok && i < data->buffer_views_count; i++)
        ok = !data->buffer_views[i].has_meshopt_compression || unpack_view(&data->buffer_views[i]) ||
             g3d_fail("'%s' has damaged compressed data", path);
    ok = ok && read_scene(scene, &options, data, folder, objects, warnings);
    cgltf_free(data);
    free(folder);
    free(file);
    return ok;
}
