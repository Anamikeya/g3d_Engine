#include "gltf.h"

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
    if (small) {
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

static cJSON *part_primitive(writer *w, const g3d_part *part, const int *material_map)
{
    cJSON *primitive = cJSON_CreateObject(), *attributes = cJSON_AddObjectToObject(primitive, "attributes");
    /* Only what this part uses: tangents need a normal map, colours a shadow. */
    bool tangents = false, shaded = false;
    for (int i = 0; i < part->vertex_count; i++) {
        tangents = tangents || part->vertices[i].tangent[3] != 0;
        shaded = shaded || part->vertices[i].shade < 1;
    }
    size_t tangent_at = 32, color_at = tangents ? 48 : 32, stride = color_at + (shaded ? 4 : 0);
    uint8_t *packed = g3d_alloc((size_t)part->vertex_count, stride);
    for (int i = 0; i < part->vertex_count; i++) {
        const g3d_vertex *v = &part->vertices[i];
        uint8_t *out = packed + (size_t)i * stride;
        memcpy(out, v, 32);
        if (tangents) {
            float t[4] = { v->tangent[0], v->tangent[1], v->tangent[2], v->tangent[3] < 0 ? -1.0f : 1.0f };
            g3d_vec3 unit = g3d_normalize(g3d_v3(t[0], t[1], t[2]));
            if (g3d_dot(unit, unit) < 0.5f)
                unit = g3d_normalize(g3d_cross(v->normal, fabsf(v->normal.y) < 0.9f ? g3d_v3(0, 1, 0) : g3d_v3(1, 0, 0)));
            memcpy(t, &unit, sizeof unit);
            memcpy(out + tangent_at, t, sizeof t);
        }
        if (shaded) {
            uint8_t shade = (uint8_t)(255 * g3d_clamp(v->shade, 0, 1) + 0.5f);
            const uint8_t color[4] = { shade, shade, shade, 255 };
            memcpy(out + color_at, color, sizeof color);
        }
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

/* Letters, digits, dot, dash and underscore only, so names work as files on
   every system and need no escaping in a URI. */
static void safe_file_name(const g3d_scene *scene, int image, char *out, size_t size)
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
    snprintf(out, size, "%s%s.%s", stem, number, scene->images[image]->jpeg ? "jpg" : "png");
}

static bool write_images(writer *w, const g3d_scene *scene, const g3d_export *options, const bool *used,
                         int *image_map, cJSON *report, cJSON *warnings)
{
    cJSON *images = cJSON_CreateArray(), *listed = cJSON_AddArrayToObject(report, "textures");
    double pixels = 0;
    int count = 0;
    bool ok = true;
    for (int i = 0; ok && i < scene->image_count; i++) {
        if (!used[i])
            continue;
        const g3d_image *image = scene->images[i];
        uint8_t *data;
        size_t size;
        int width, height;
        ok = g3d_image_encode(image, options->max_texture, &data, &size, &width, &height);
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
            safe_file_name(scene, i, file, sizeof file);
            snprintf(uri, sizeof uri, "%s/%s", options->textures, file);
            const char *slash = strrchr(options->path, '/'), *back = strrchr(options->path, '\\');
            slash = back > slash ? back : slash;
            snprintf(path, sizeof path, "%.*s%s", slash ? (int)(slash + 1 - options->path) : 0, options->path, uri);
            ok = g3d_write_file(path, data, size);
            cJSON_AddStringToObject(json, "uri", uri);
            cJSON_AddStringToObject(entry, "file", uri);
        } else {
            cJSON_AddNumberToObject(json, "bufferView", add_view(w, data, size, 0, 0));
        }
        cJSON_AddStringToObject(json, "mimeType", image->jpeg ? "image/jpeg" : "image/png");
        image_map[i] = count++;
        pixels += (double)width * height;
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
            cJSON_AddNumberToObject(texture, "source", i);
            cJSON_AddItemToArray(textures, texture);
        }
        cJSON_AddItemToObject(w->root, "images", images);
    } else {
        cJSON_Delete(images);
    }
    /* With mipmaps. ASTC 6x6 stores 36 pixels in 16 bytes. */
    cJSON_AddNumberToObject(report, "texture_memory_kb_uncompressed", floor(pixels * 4 * 4 / 3 / 1024 + 0.5));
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
    bool ok = g3d_write_file(path, file, total);
    cJSON_AddNumberToObject(report, "file_bytes", (double)total);
    free(file);
    cJSON_free(json);
    return ok;
}

bool g3d_gltf_write(const g3d_scene *scene, const g3d_export *options, cJSON *report, cJSON *warnings)
{
    writer w = { cJSON_CreateObject(), NULL, NULL, NULL, 0, 0 };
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
        cJSON_AddItemToArray(add_scene(scenes, options->name), cJSON_CreateNumber(0));
        bool extras = options->model_count > 1 || options->collision_count;
        cJSON *all = extras ? add_scene(scenes, "all_parts") : NULL;
        cJSON *lods = cJSON_CreateArray();
        for (int i = 0; i < options->model_count; i++) {
            char name[G3D_NAME_MAX + 24];
            snprintf(name, sizeof name, i ? "%s_LOD%d" : "%s", options->name, i);
            cJSON *primitives = cJSON_CreateArray();
            for (int p = 0; p < options->models[i].part_count; p++)
                cJSON_AddItemToArray(primitives, part_primitive(&w, &options->models[i].parts[p], material_map));
            int node = add_node(nodes, meshes, name, primitives);
            if (all)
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
            cJSON_AddItemToArray(cJSON_AddArrayToObject(w.root, "extensionsUsed"), cJSON_CreateString("MSFT_lod"));
        } else {
            cJSON_Delete(lods);
        }
        for (int i = 0; i < options->collision_count; i++) {
            char name[G3D_NAME_MAX + 24];
            snprintf(name, sizeof name, i ? "%s_collision_%d" : "%s_collision", options->name, i + 1);
            cJSON *primitives = cJSON_CreateArray();
            cJSON_AddItemToArray(primitives, collision_primitive(&w, &options->collisions[i]));
            cJSON_AddItemToArray(all, cJSON_CreateNumber(add_node(nodes, meshes, name, primitives)));
        }
        cJSON *buffer = cJSON_CreateObject();
        cJSON_AddNumberToObject(buffer, "byteLength", w.size);
        cJSON_AddItemToArray(cJSON_AddArrayToObject(w.root, "buffers"), buffer);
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
    if (!view->texture || !view->texture->image)
        return -1;
    if (view->has_transform)
        warn(warnings, "a texture offset or scale (KHR_texture_transform) was ignored");
    if (view->texcoord)
        warn(warnings, "a texture uses a second UV set; the first one is used instead");
    return images[view->texture->image - data->images];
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

static bool read_node(g3d_scene *scene, const cgltf_data *data, const cgltf_node *node, const int *materials,
                      cJSON *objects, cJSON *warnings)
{
    float world[16];
    cgltf_node_transform_world(node, world);
    g3d_mesh mesh = g3d_mesh_new();
    bool smooth = false;
    if (node->skin)
        warn(warnings, "the skeleton and animation were not kept; the model is in its rest pose");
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
        int base = mesh.vert_count;
        for (size_t v = 0; v < position->count; v++) {
            g3d_vec3 p = { 0, 0, 0 };
            cgltf_accessor_read_float(position, v, &p.x, 3);
            p = node->skin && joints && weights ? rest_position(node->skin, joints, weights, v, p)
                                                : transform_point(world, p);
            g3d_mesh_vertex(&mesh, p);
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
    g3d_scene_add_object(scene, name, mesh);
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
    for (size_t i = 0; ok && i < data->images_count; i++)
        ok = read_image(scene, options, folder, &data->images[i], &images[i]);
    for (size_t i = 0; ok && i < data->materials_count; i++)
        read_material(scene, data, &data->materials[i], images, &materials[i], warnings);
    const cgltf_scene *shown = data->scene ? data->scene : data->scenes_count ? data->scenes : NULL;
    for (size_t i = 0; ok && i < data->nodes_count; i++)
        if (data->nodes[i].mesh && (!shown || in_scene(&data->nodes[i], shown)))
            ok = read_node(scene, data, &data->nodes[i], materials, objects, warnings);
    if (ok && data->animations_count)
        warn(warnings, "the skeleton and animation were not kept; the model is in its rest pose");
    free(images);
    free(materials);
    return ok && (cJSON_GetArraySize(objects) || g3d_fail("the file has no triangle meshes"));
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
    ok = ok && (cgltf_validate(data) == cgltf_result_success || g3d_fail("'%s' has damaged mesh data", path));
    for (size_t i = 0; ok && i < data->buffer_views_count; i++)
        if (data->buffer_views[i].has_meshopt_compression)
            ok = g3d_fail("'%s' uses mesh compression, which is not supported; export it without compression", path);
    ok = ok && read_scene(scene, &options, data, folder, objects, warnings);
    cgltf_free(data);
    free(folder);
    free(file);
    return ok;
}
