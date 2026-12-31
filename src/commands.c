#include "commands.h"

#include "animation.h"
#include "bake.h"
#include "cards.h"
#include "cutout.h"
#include "gltf.h"
#include "render.h"

#include <float.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HISTORY_LIMIT 20

/* ---- Reading parameters. The table has already checked their types. ---- */

static const cJSON *get(const cJSON *c, const char *key) { return cJSON_GetObjectItemCaseSensitive(c, key); }

static float number(const cJSON *c, const char *key, float fallback)
{
    const cJSON *item = get(c, key);
    return item ? (float)item->valuedouble : fallback;
}

static int integer(const cJSON *c, const char *key, int fallback)
{
    const cJSON *item = get(c, key);
    return item ? item->valueint : fallback;
}

static bool boolean(const cJSON *c, const char *key, bool fallback)
{
    const cJSON *item = get(c, key);
    return item ? cJSON_IsTrue(item) : fallback;
}

static const char *string(const cJSON *c, const char *key, const char *fallback)
{
    const cJSON *item = get(c, key);
    return item ? item->valuestring : fallback;
}

static bool numbers(const cJSON *item, float *out, int count)
{
    if (!cJSON_IsArray(item) || cJSON_GetArraySize(item) != count)
        return false;
    const cJSON *value;
    cJSON_ArrayForEach(value, item)
    {
        if (!cJSON_IsNumber(value) || !(fabs(value->valuedouble) <= 1e6))
            return false;
        *out++ = (float)value->valuedouble;
    }
    return true;
}

static g3d_vec3 vector(const cJSON *c, const char *key, g3d_vec3 fallback)
{
    numbers(get(c, key), &fallback.x, 3);
    return fallback;
}

static bool parse_color(const char *text, float *rgba)
{
    size_t length = strlen(text);
    if (text[0] != '#' || (length != 7 && length != 9) || strspn(text + 1, "0123456789abcdefABCDEF") != length - 1)
        return false;
    for (size_t i = 0; i < 4; i++) {
        char pair[3] = { 'f', 'f', 0 };
        if (1 + 2 * i < length)
            memcpy(pair, text + 1 + 2 * i, 2);
        rgba[i] = (float)strtol(pair, NULL, 16) / 255.0f;
    }
    return true;
}

static uint32_t color_code(const cJSON *c, const char *key, const char *fallback)
{
    return (uint32_t)strtoul(string(c, key, fallback) + 1, NULL, 16);
}

static int axis_of(const cJSON *c, const char *fallback) { return string(c, "axis", fallback)[0] - 'x'; }

/* Position of a string in a list like "a|b|c", or -1. */
static int choice(const char *choices, const char *value)
{
    size_t length = strlen(value);
    for (int i = 0;; i++) {
        size_t size = strcspn(choices, "|");
        if (size == length && !strncmp(choices, value, length))
            return i;
        if (!choices[size])
            return -1;
        choices += size + 1;
    }
}

/* ---- Results ---- */

static void add_rounded(cJSON *array, double value)
{
    cJSON_AddItemToArray(array, cJSON_CreateNumber(floor(value * 10000 + 0.5) / 10000));
}

static void put_number(cJSON *result, const char *key, double value)
{
    cJSON_AddNumberToObject(result, key, floor(value * 10000 + 0.5) / 10000);
}

static void put_vector(cJSON *result, const char *key, g3d_vec3 v)
{
    cJSON *array = cJSON_AddArrayToObject(result, key);
    add_rounded(array, v.x);
    add_rounded(array, v.y);
    add_rounded(array, v.z);
}

static void put_warning(cJSON *result, const char *format, ...)
{
    char text[400];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    cJSON *list = cJSON_GetObjectItemCaseSensitive(result, "warnings");
    if (!list)
        list = cJSON_AddArrayToObject(result, "warnings");
    cJSON_AddItemToArray(list, cJSON_CreateString(text));
}

/* Leaves and decals are flat on purpose, so only the rest is checked. */
static g3d_check check_solid(const g3d_mesh *mesh, int *flat)
{
    g3d_mesh solid = g3d_mesh_clone(mesh), cards;
    g3d_take_cards(&solid, 1, &cards);
    g3d_check check = g3d_mesh_check(&solid);
    *flat = cards.face_count;
    g3d_mesh_free(&cards);
    g3d_mesh_free(&solid);
    return check;
}

static void put_object(cJSON *result, const g3d_object *object)
{
    g3d_bounds bounds = g3d_mesh_bounds(&object->mesh);
    cJSON_AddStringToObject(result, "object", object->name);
    cJSON_AddNumberToObject(result, "faces", object->mesh.face_count);
    cJSON_AddNumberToObject(result, "triangles", g3d_mesh_triangles(&object->mesh));
    if (!object->mesh.face_count)
        return;
    put_vector(result, "min", bounds.min);
    put_vector(result, "max", bounds.max);
    int flat;
    g3d_check check = check_solid(&object->mesh, &flat);
    if (flat)
        cJSON_AddNumberToObject(result, "flat_faces", flat);
    if (check.open_edges)
        cJSON_AddNumberToObject(result, "open_edges", check.open_edges);
    if (check.bad_edges)
        cJSON_AddNumberToObject(result, "bad_edges", check.bad_edges);
}

/* ---- Finding things ---- */

static bool resolve_path(const g3d_session *session, const char *path, char **out)
{
    if (!*path)
        return g3d_fail("the file name is empty");
    if (session->confined && !g3d_path_is_inside(path))
        return g3d_fail("'%s' is outside the project folder; use a relative path without '..'", path);
    bool absolute = path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
    const char *root = absolute ? "" : session->root;
    size_t size = strlen(root) + strlen(path) + 2;
    *out = g3d_alloc(size, 1);
    snprintf(*out, size, "%s%s%s", root, *root ? "/" : "", path);
    return true;
}

static g3d_object *find_object(g3d_session *session, const char *name)
{
    int index = g3d_scene_find_object(&session->scene, name);
    if (index >= 0)
        return &session->scene.objects[index];
    char list[300] = "";
    for (int i = 0; i < session->scene.object_count && strlen(list) < 200; i++) {
        strcat(list, i ? ", " : "");
        strcat(list, session->scene.objects[i].name);
    }
    g3d_fail("there is no object '%s'; the scene has: %s", name, *list ? list : "nothing yet");
    return NULL;
}

static g3d_object *target(g3d_session *session, const cJSON *c) { return find_object(session, string(c, "object", "")); }

/* Flags for the objects named by a string or list; all when it is absent. */
static bool find_objects(g3d_session *session, const cJSON *names, bool **out)
{
    int count = session->scene.object_count;
    bool *use = g3d_alloc((size_t)count, sizeof *use);
    bool ok = true;
    if (!names) {
        for (int i = 0; i < count; i++)
            use[i] = true;
    } else if (cJSON_IsString(names)) {
        const g3d_object *object = find_object(session, names->valuestring);
        ok = object != NULL;
        if (ok)
            use[object - session->scene.objects] = true;
    } else {
        const cJSON *name;
        cJSON_ArrayForEach(name, names)
        {
            const g3d_object *object = ok ? find_object(session, name->valuestring) : NULL;
            ok = ok && object;
            if (object)
                use[object - session->scene.objects] = true;
        }
    }
    if (ok && !count)
        ok = g3d_fail("the scene is empty; use 'add' first");
    if (!ok) {
        free(use);
        return false;
    }
    *out = use;
    return true;
}

static bool check_new_name(const char *name, int taken)
{
    if (!*name || strlen(name) >= G3D_NAME_MAX - 12)
        return g3d_fail("a name needs 1 to %d characters", G3D_NAME_MAX - 13);
    return taken < 0 || g3d_fail("the name '%s' is already used", name);
}

/* ---- Selecting faces ---- */

#define SIDES "right|left|top|bottom|front|back"
#define SELECT_HELP \
    "Which faces. A word: all, last (made by the last edit), rest (all others), top, bottom, left, right, front, back, sides. Or an " \
    "object whose conditions must all hold: direction [x,y,z] or a side, angle (degrees from it, default 45), " \
    "furthest (a side: only faces at that end), min and max [x,y,z] (region holding the face centre), material, " \
    "faces [ids from inspect]."

static bool side_direction(const char *name, g3d_vec3 *out)
{
    int side = choice(SIDES, name);
    if (side < 0)
        return false;
    float sign = side & 1 ? -1.0f : 1.0f;
    *out = g3d_v3(side / 2 == 0 ? sign : 0, side / 2 == 1 ? sign : 0, side / 2 == 2 ? sign : 0);
    return true;
}

static void keep_direction(g3d_mesh *mesh, g3d_vec3 direction, float angle)
{
    float limit = cosf(g3d_radians(angle)) - 1e-4f;
    for (int f = 0; f < mesh->face_count; f++)
        if (g3d_dot(g3d_face_normal(mesh, f), g3d_normalize(direction)) < limit)
            mesh->faces[f].selected = false;
}

static bool keep_furthest(g3d_mesh *mesh, const char *side)
{
    g3d_vec3 direction;
    if (!side_direction(side, &direction))
        return g3d_fail("'furthest' must be one of: " SIDES);
    float limit = -FLT_MAX;
    g3d_bounds bounds = g3d_mesh_bounds(mesh);
    float tolerance = 1e-3f * g3d_length(g3d_sub(bounds.max, bounds.min));
    for (int f = 0; f < mesh->face_count; f++)
        if (mesh->faces[f].selected)
            limit = fmaxf(limit, g3d_dot(g3d_face_center(mesh, f), direction));
    for (int f = 0; f < mesh->face_count; f++)
        if (g3d_dot(g3d_face_center(mesh, f), direction) < limit - tolerance)
            mesh->faces[f].selected = false;
    return true;
}

static bool select_word(g3d_mesh *mesh, const char *word)
{
    g3d_vec3 direction;
    if (!strcmp(word, "last"))
        return true;
    bool rest = !strcmp(word, "rest");
    for (int f = 0; f < mesh->face_count; f++)
        mesh->faces[f].selected = !rest || !mesh->faces[f].selected;
    if (rest)
        return true;
    if (side_direction(word, &direction))
        keep_direction(mesh, direction, 45);
    else if (!strcmp(word, "sides"))
        for (int f = 0; f < mesh->face_count; f++)
            mesh->faces[f].selected = fabsf(g3d_face_normal(mesh, f).y) < 0.7f;
    else if (strcmp(word, "all"))
        return g3d_fail("'select' cannot be '%s'; use all, last, rest, sides, " SIDES ", or an object", word);
    return true;
}

static bool select_filter(const g3d_scene *scene, g3d_mesh *mesh, const cJSON *filter)
{
    const cJSON *item = get(filter, "faces");
    if (item) {
        const cJSON *id;
        for (int f = 0; f < mesh->face_count; f++)
            mesh->faces[f].selected = false;
        if (!cJSON_IsArray(item))
            return g3d_fail("'faces' must be a list of face ids");
        cJSON_ArrayForEach(id, item)
        {
            if (!cJSON_IsNumber(id) || id->valueint < 0 || id->valueint >= mesh->face_count)
                return g3d_fail("face ids go from 0 to %d; get them from inspect with faces: true",
                                mesh->face_count - 1);
            mesh->faces[id->valueint].selected = true;
        }
    }
    float angle = 45;
    if ((item = get(filter, "angle"))) {
        if (!cJSON_IsNumber(item) || item->valuedouble <= 0 || item->valuedouble > 180)
            return g3d_fail("'angle' must be a number of degrees up to 180");
        angle = (float)item->valuedouble;
    }
    if ((item = get(filter, "direction"))) {
        g3d_vec3 direction;
        if (!numbers(item, &direction.x, 3) && !(cJSON_IsString(item) && side_direction(item->valuestring, &direction)))
            return g3d_fail("'direction' must be [x, y, z] or one of: " SIDES);
        keep_direction(mesh, direction, angle);
    }
    for (int end = 0; end < 2; end++) {
        g3d_vec3 limit;
        if (!(item = get(filter, end ? "max" : "min")))
            continue;
        if (!numbers(item, &limit.x, 3))
            return g3d_fail("'min' and 'max' must be [x, y, z]");
        for (int f = 0; f < mesh->face_count; f++) {
            g3d_vec3 d = g3d_mul(g3d_sub(g3d_face_center(mesh, f), limit), end ? -1.0f : 1.0f);
            if (d.x < -1e-5f || d.y < -1e-5f || d.z < -1e-5f)
                mesh->faces[f].selected = false;
        }
    }
    if ((item = get(filter, "material"))) {
        int material = cJSON_IsString(item) ? g3d_scene_find_material(scene, item->valuestring) : -1;
        if (material < 0)
            return g3d_fail("'material' in select must name an existing material");
        for (int f = 0; f < mesh->face_count; f++)
            if (mesh->faces[f].material != material)
                mesh->faces[f].selected = false;
    }
    if ((item = get(filter, "furthest")))
        return keep_furthest(mesh, cJSON_IsString(item) ? item->valuestring : "");
    return true;
}

/* Sets the `selected` flags. Returns the number of faces, or 0 on failure. */
static int select_faces(const g3d_scene *scene, g3d_object *object, const cJSON *c)
{
    static const char *const known = "direction|angle|furthest|min|max|material|faces";
    const cJSON *select = get(c, "select");
    g3d_mesh *mesh = &object->mesh;
    const char *word = cJSON_IsString(select) ? select->valuestring : "all";
    if (select && !cJSON_IsString(select) && !cJSON_IsObject(select))
        return g3d_fail("'select' must be a word or an object; see help for this command");
    if (!select_word(mesh, word))
        return 0;
    if (cJSON_IsObject(select)) {
        const cJSON *item;
        cJSON_ArrayForEach(item, select) if (choice(known, item->string) < 0) return g3d_fail(
            "'select' has no condition '%s'; it accepts: %s", item->string, known);
        if (!select_filter(scene, mesh, select))
            return 0;
    }
    int count = 0;
    for (int f = 0; f < mesh->face_count; f++)
        count += mesh->faces[f].selected;
    return count ? count : (int)g3d_fail("no face of '%s' matches 'select'", object->name);
}

/* ---- Shapes ---- */

static bool read_points(const cJSON *c, const char *key, int minimum, int width, float **out, int *count)
{
    const cJSON *list = get(c, key), *item;
    int size = cJSON_GetArraySize(list), used = 0;
    if (!cJSON_IsArray(list) || size < minimum || size > 100000)
        return g3d_fail("'%s' must be a list of at least %d points", key, minimum);
    float *points = g3d_alloc((size_t)size, (size_t)width * sizeof *points);
    cJSON_ArrayForEach(item, list)
    {
        if (!numbers(item, points + used * width, width)) {
            free(points);
            return g3d_fail("point %d of '%s' must be a list of %d numbers", used, key, width);
        }
        used++;
    }
    *out = points;
    *count = size;
    return true;
}

static bool make_tube(const cJSON *c, g3d_mesh *mesh)
{
    float *path;
    int count;
    if (!read_points(c, "points", 2, 3, &path, &count))
        return false;
    float *radii = g3d_alloc((size_t)count, sizeof *radii);
    for (int i = 0; i < count; i++)
        radii[i] = number(c, "radius", 0.1f);
    const cJSON *list = get(c, "radii");
    bool ok = !list || numbers(list, radii, count) || g3d_fail("'radii' needs one number per point (%d)", count);
    for (int i = 0; ok && i < count; i++)
        ok = radii[i] >= 0 || g3d_fail("radius %d is negative", i);
    ok = ok && g3d_shape_tube(mesh, (const g3d_vec3 *)path, radii, count, integer(c, "segments", 8));
    free(radii);
    free(path);
    return ok;
}

static bool make_custom(const cJSON *c, g3d_mesh *mesh)
{
    float *points;
    int count, index = 0;
    if (!read_points(c, "points", 3, 3, &points, &count))
        return false;
    for (int i = 0; i < count; i++)
        g3d_mesh_vertex(mesh, g3d_v3(points[3 * i], points[3 * i + 1], points[3 * i + 2]));
    free(points);
    const cJSON *face, *id;
    cJSON_ArrayForEach(face, get(c, "faces"))
    {
        int corners[64], used = 0;
        cJSON_ArrayForEach(id, face)
        {
            if (used == 64 || !cJSON_IsNumber(id) || id->valueint < 0 || id->valueint >= count)
                return g3d_fail("face %d must list up to 64 point numbers from 0 to %d", index, count - 1);
            corners[used++] = id->valueint;
        }
        if (g3d_mesh_face(mesh, corners, used, NULL) < 0)
            return g3d_fail("face %d needs at least 3 different points", index);
        index++;
    }
    return index > 0 || g3d_fail("shape 'mesh' needs 'faces': lists of point numbers, counter-clockwise from outside");
}

#define SHAPES "box|plane|cylinder|cone|sphere|icosphere|torus|lathe|tube|prism|mesh"

static bool make_shape(const cJSON *c, g3d_mesh *mesh)
{
    int shape = choice(SHAPES, string(c, "shape", "box")), segments = integer(c, "segments", 16);
    float radius = number(c, "radius", 0.5f), height = number(c, "height", 1), *points;
    g3d_vec3 size = vector(c, "size", g3d_v3(1, 1, 1));
    int count;
    if (size.x <= 0 || size.y <= 0 || size.z <= 0)
        return g3d_fail("'size' must be above 0 on every axis");
    bool ok = true;
    switch (shape) {
    case 0: g3d_shape_box(mesh, size); return true;
    case 1: g3d_shape_plane(mesh, size.x, size.z); return true;
    case 2:
    case 3: {
        g3d_vec2 profile[2] = { { radius, -height / 2 }, { shape == 3 ? number(c, "top", 0) : number(c, "top", radius), height / 2 } };
        return g3d_shape_lathe(mesh, profile, 2, segments, false);
    }
    case 4: {
        int rings = segments / 2 < 3 ? 3 : segments / 2;
        g3d_vec2 *profile = g3d_alloc((size_t)rings + 1, sizeof *profile);
        for (int i = 0; i <= rings; i++) {
            float a = G3D_PI * (float)i / (float)rings;
            profile[i] = g3d_v2(i && i < rings ? radius * sinf(a) : 0, -radius * cosf(a));
        }
        ok = g3d_shape_lathe(mesh, profile, rings + 1, segments, false);
        free(profile);
        return ok;
    }
    case 5: g3d_shape_icosphere(mesh, radius, integer(c, "detail", 2)); return true;
    case 6: {
        float thickness = number(c, "thickness", radius / 4);
        if (thickness >= radius)
            return g3d_fail("'thickness' (%g) must be smaller than 'radius' (%g)", thickness, radius);
        g3d_shape_torus(mesh, radius, thickness, segments, integer(c, "sides", 8));
        return true;
    }
    case 7:
        if (!read_points(c, "points", 2, 2, &points, &count))
            return false;
        ok = g3d_shape_lathe(mesh, (const g3d_vec2 *)points, count, segments, boolean(c, "loop", false));
        free(points);
        return ok;
    case 8: return make_tube(c, mesh);
    case 9:
        if (!read_points(c, "points", 3, 2, &points, &count))
            return false;
        ok = g3d_shape_prism(mesh, (const g3d_vec2 *)points, count, number(c, "depth", 0.1f));
        free(points);
        return ok;
    default: return make_custom(c, mesh);
    }
}

static bool run_add(g3d_session *session, const cJSON *c, cJSON *result)
{
    const char *name = string(c, "name", "");
    if (!check_new_name(name, g3d_scene_find_object(&session->scene, name)))
        return false;
    g3d_mesh mesh = g3d_mesh_new();
    if (!make_shape(c, &mesh)) {
        g3d_mesh_free(&mesh);
        return false;
    }
    g3d_vec3 at = vector(c, "at", g3d_v3(0, 0, 0)), rotate = vector(c, "rotate", g3d_v3(0, 0, 0));
    for (int v = 0; v < mesh.vert_count; v++)
        mesh.verts[v] = g3d_add(g3d_rotate(mesh.verts[v], rotate), at);
    for (int f = 0; f < mesh.face_count; f++)
        mesh.faces[f].selected = true;
    put_object(result, g3d_scene_add_object(&session->scene, name, mesh));
    return true;
}

/* ---- Edits ---- */

static void moved(g3d_mesh *mesh)
{
    if (mesh->uv_method != G3D_UV_IMPORTED)
        mesh->uv_valid = false;
}

static bool run_transform(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object || !select_faces(&session->scene, object, c))
        return false;
    g3d_mesh *mesh = &object->mesh;
    bool *use = g3d_alloc((size_t)mesh->vert_count, sizeof *use);
    g3d_bounds bounds = g3d_bounds_empty();
    for (int f = 0; f < mesh->face_count; f++)
        for (int i = 0; mesh->faces[f].selected && i < mesh->faces[f].count; i++) {
            int v = mesh->corners[mesh->faces[f].first + i].vertex;
            use[v] = true;
            g3d_bounds_add(&bounds, mesh->verts[v]);
        }
    g3d_vec3 pivot = vector(c, "pivot", g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f));
    g3d_vec3 move = vector(c, "move", g3d_v3(0, 0, 0)), rotate = vector(c, "rotate", g3d_v3(0, 0, 0));
    g3d_vec3 scale = { 1, 1, 1 };
    const cJSON *item = get(c, "scale");
    if (cJSON_IsNumber(item))
        scale = g3d_mul(scale, (float)item->valuedouble);
    else if (item && !numbers(item, &scale.x, 3)) {
        free(use);
        return g3d_fail("'scale' must be a number or [x, y, z]");
    }
    if (scale.x * scale.y * scale.z == 0) {
        free(use);
        return g3d_fail("'scale' cannot be 0");
    }
    for (int v = 0; v < mesh->vert_count; v++) {
        if (!use[v])
            continue;
        g3d_vec3 p = g3d_sub(mesh->verts[v], pivot);
        p = g3d_rotate(g3d_v3(p.x * scale.x, p.y * scale.y, p.z * scale.z), rotate);
        mesh->verts[v] = g3d_add(g3d_add(p, pivot), move);
    }
    free(use);
    if (scale.x * scale.y * scale.z < 0 && !get(c, "select"))
        g3d_mesh_flip(mesh);
    moved(mesh);
    put_object(result, object);
    return true;
}

static bool run_extrude(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object || !select_faces(&session->scene, object, c))
        return false;
    g3d_vec3 direction = vector(c, "direction", g3d_v3(0, 0, 0));
    if (get(c, "direction") && g3d_length(direction) < 1e-6f)
        return g3d_fail("'direction' cannot be zero");
    g3d_extrude(&object->mesh, number(c, "distance", 0), get(c, "direction") ? &direction : NULL, number(c, "scale", 1));
    put_object(result, object);
    return true;
}

static bool run_inset(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object || !select_faces(&session->scene, object, c) ||
        !g3d_inset(&object->mesh, number(c, "amount", 0), number(c, "depth", 0)))
        return false;
    put_object(result, object);
    return true;
}

static bool run_bevel(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    float amount = number(c, "amount", 0), used = amount;
    if (!object || !select_faces(&session->scene, object, c) || !g3d_bevel(&object->mesh, &used, number(c, "angle", 30)))
        return false;
    put_object(result, object);
    if (used != amount)
        put_warning(result, "a bevel of %g does not fit, so %.4g was used", amount, used);
    return true;
}

static bool run_subdivide(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object)
        return false;
    for (int i = 0; i < integer(c, "levels", 1); i++)
        if (!g3d_subdivide(&object->mesh, boolean(c, "smooth", true)))
            return false;
    put_object(result, object);
    return true;
}

static bool run_delete_faces(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    int count = object ? select_faces(&session->scene, object, c) : 0;
    if (!count)
        return false;
    if (count == object->mesh.face_count)
        return g3d_fail("this would delete every face; use 'delete' to remove the object");
    g3d_delete_selected(&object->mesh);
    put_object(result, object);
    return true;
}

static bool run_mirror(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object)
        return false;
    g3d_mirror(&object->mesh, axis_of(c, "x"), number(c, "offset", 0));
    put_object(result, object);
    return true;
}

static bool run_array(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object)
        return false;
    int count = integer(c, "count", 2);
    if (object->mesh.face_count > G3D_MAX_FACES / count)
        return g3d_fail("the result would have more than %d faces", G3D_MAX_FACES);
    g3d_vec3 move = vector(c, "move", g3d_v3(0, 0, 0)), rotate = vector(c, "rotate", g3d_v3(0, 0, 0));
    g3d_vec3 pivot = vector(c, "pivot", g3d_v3(0, 0, 0));
    if (g3d_length(move) + g3d_length(rotate) == 0)
        return g3d_fail("give 'move' or 'rotate', or the copies would all be in the same place");
    g3d_mesh copy = g3d_mesh_clone(&object->mesh);
    for (int i = 1; i < count; i++) {
        for (int v = 0; v < copy.vert_count; v++)
            copy.verts[v] = g3d_add(g3d_add(g3d_rotate(g3d_sub(copy.verts[v], pivot), rotate), pivot), move);
        g3d_mesh_append(&object->mesh, &copy);
    }
    g3d_mesh_free(&copy);
    moved(&object->mesh);
    put_object(result, object);
    return true;
}

static bool run_deform(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object)
        return false;
    int type = choice("taper|twist|roughen", string(c, "type", ""));
    const char *needed[3] = { "factor", "angle", "amount" };
    if (!get(c, needed[type]))
        return g3d_fail("deform type '%s' needs '%s'", string(c, "type", ""), needed[type]);
    if (type == 0)
        g3d_taper(&object->mesh, axis_of(c, "y"), number(c, "factor", 1));
    else if (type == 1)
        g3d_twist(&object->mesh, axis_of(c, "y"), number(c, "angle", 0));
    else
        g3d_roughen(&object->mesh, number(c, "amount", 0), number(c, "size", 0.25f), integer(c, "seed", 1));
    put_object(result, object);
    return true;
}

static bool run_shade(g3d_session *session, const cJSON *c, cJSON *result)
{
    bool *use;
    if (!find_objects(session, get(c, "object"), &use))
        return false;
    for (int i = 0; i < session->scene.object_count; i++)
        if (use[i])
            session->scene.objects[i].mesh.smooth_angle = number(c, "angle", 30);
    free(use);
    put_number(result, "angle", number(c, "angle", 30));
    return true;
}

static bool run_flip(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object)
        return false;
    g3d_mesh_flip(&object->mesh);
    moved(&object->mesh);
    put_object(result, object);
    return true;
}

static bool run_duplicate(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    const char *name = string(c, "name", "");
    if (!object || !check_new_name(name, g3d_scene_find_object(&session->scene, name)))
        return false;
    g3d_mesh mesh = g3d_mesh_clone(&object->mesh);
    g3d_vec3 move = vector(c, "move", g3d_v3(0, 0, 0));
    for (int v = 0; v < mesh.vert_count; v++)
        mesh.verts[v] = g3d_add(mesh.verts[v], move);
    moved(&mesh);
    int root = object->root;
    float softness = object->softness;
    object = g3d_scene_add_object(&session->scene, name, mesh);
    object->root = root;
    object->softness = softness;
    put_object(result, object);
    return true;
}

static bool run_join(g3d_session *session, const cJSON *c, cJSON *result)
{
    bool *use;
    const cJSON *names = get(c, "object");
    if (!find_objects(session, names, &use))
        return false;
    g3d_scene *scene = &session->scene;
    int into = -1, count = 0, root = -1;
    for (int i = 0; i < scene->object_count; i++) {
        count += use[i];
        into = into < 0 && use[i] ? i : into;
        if (use[i] && scene->objects[i].root >= 0) {
            if (root >= 0 && root != scene->objects[i].root) {
                free(use);
                return g3d_fail("these objects are attached to different skeletons");
            }
            root = scene->objects[i].root;
        }
    }
    if (count < 2) {
        free(use);
        return g3d_fail("join needs at least two different objects");
    }
    bool mixed = false;
    for (int i = into; i < scene->object_count; i++)
        mixed = mixed || (use[i] && scene->objects[i].mesh.smooth_angle > scene->objects[into].mesh.smooth_angle + 10);
    if (mixed)
        put_warning(result, "the first object's 'shade' angle of %g now holds for all, so rounded parts can look faceted; change it with 'shade'",
                    scene->objects[into].mesh.smooth_angle);
    for (int i = scene->object_count - 1; i > into; i--)
        if (use[i]) {
            g3d_mesh_append(&scene->objects[into].mesh, &scene->objects[i].mesh);
            g3d_scene_remove_object(scene, i);
        }
    free(use);
    scene->objects[into].root = root;
    moved(&scene->objects[into].mesh);
    const char *name = string(c, "name", scene->objects[into].name);
    int taken = g3d_scene_find_object(scene, name);
    if (!check_new_name(name, taken == into ? -1 : taken))
        return false;
    if (name != scene->objects[into].name)
        snprintf(scene->objects[into].name, G3D_NAME_MAX, "%s", name);
    put_object(result, &scene->objects[into]);
    return true;
}

static bool run_boolean(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    g3d_object *object = target(session, c);
    if (!object)
        return false;
    int index = (int)(object - scene->objects);
    g3d_boolean_type type = (g3d_boolean_type)choice("subtract|union|intersect", string(c, "type", "subtract"));
    bool *use = NULL;
    if (get(c, "with") && !find_objects(session, get(c, "with"), &use))
        return false;
    if (!use && type != G3D_UNION)
        return g3d_fail("name the other objects in 'with'");
    if (use && use[index]) {
        free(use);
        return g3d_fail("'with' cannot include the object itself");
    }
    /* Bare cutters are common; their walls look like most of the object does. */
    const g3d_mesh *mesh = &object->mesh;
    int main_face = 0;
    float largest = -1;
    for (int f = 0; f < mesh->face_count; f++) {
        float area = g3d_length(g3d_face_area_normal(mesh, f));
        if (area > largest) {
            largest = area;
            main_face = f;
        }
    }
    g3d_face like = mesh->face_count ? mesh->faces[main_face] : (g3d_face){ .material = -1, .strip = -1 };
    g3d_mesh other = g3d_mesh_new();
    for (int i = 0; use && i < scene->object_count; i++)
        if (use[i])
            g3d_mesh_append(&other, &scene->objects[i].mesh);
    for (int f = 0; f < other.face_count; f++)
        if (other.faces[f].material < 0) {
            other.faces[f].material = like.material;
            other.faces[f].strip = like.strip;
        }
    bool ok = g3d_boolean(&object->mesh, use ? &other : NULL, type);
    g3d_mesh_free(&other);
    if (ok && use && !boolean(c, "keep", false)) {
        for (int i = scene->object_count - 1; i >= 0; i--)
            if (use[i]) {
                g3d_scene_remove_object(scene, i);
                index -= i < index;
            }
    }
    free(use);
    if (!ok)
        return false;
    put_object(result, &scene->objects[index]);
    put_number(result, "volume", g3d_mesh_volume(&scene->objects[index].mesh));
    return true;
}

static bool run_delete(g3d_session *session, const cJSON *c, cJSON *result)
{
    bool *use;
    if (!find_objects(session, get(c, "object"), &use))
        return false;
    int count = 0;
    for (int i = session->scene.object_count - 1; i >= 0; i--)
        if (use[i]) {
            g3d_scene_remove_object(&session->scene, i);
            count++;
        }
    free(use);
    cJSON_AddNumberToObject(result, "deleted", count);
    return true;
}

/* Average texture pixels per metre, over the faces that have a color or
   normal image. 0 when there are none. */
static double mesh_density(const g3d_scene *scene, const g3d_mesh *mesh)
{
    double surface = 0, texture = 0;
    for (int f = 0; f < mesh->face_count; f++) {
        int size = g3d_material_size(scene, mesh->faces[f].material);
        if (!size)
            continue;
        const g3d_corner *c = mesh->corners + mesh->faces[f].first;
        double area = 0;
        for (int i = 1; i + 1 < mesh->faces[f].count; i++)
            area += (c[i].uv.x - c[0].uv.x) * (c[i + 1].uv.y - c[0].uv.y) -
                    (c[i].uv.y - c[0].uv.y) * (c[i + 1].uv.x - c[0].uv.x);
        texture += fabs(area) / 2 * size * size;
        surface += g3d_length(g3d_face_area_normal(mesh, f)) / 2;
    }
    return surface > 0 ? floor(sqrt(texture / surface) + 0.5) : 0;
}

static bool run_uv(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_object *object = target(session, c);
    if (!object)
        return false;
    g3d_mesh *mesh = &object->mesh;
    mesh->uv_method = (g3d_uv_method)choice("smart|box|planar|cylinder", string(c, "method", "smart"));
    mesh->uv_scale = number(c, "scale", 1);
    mesh->uv_axis = axis_of(c, "y");
    mesh->uv_valid = false;
    g3d_mesh_update_uv(mesh, session->scene.strips);
    g3d_bounds bounds = g3d_bounds_empty();
    for (int i = 0; i < mesh->corner_count; i++)
        g3d_bounds_add(&bounds, g3d_v3(mesh->corners[i].uv.x, mesh->corners[i].uv.y, 0));
    cJSON_AddStringToObject(result, "object", object->name);
    cJSON *range = cJSON_AddArrayToObject(result, "uv_range");
    add_rounded(range, bounds.min.x);
    add_rounded(range, bounds.min.y);
    add_rounded(range, bounds.max.x);
    add_rounded(range, bounds.max.y);
    return true;
}

/* ---- Materials ---- */

/* Existing material to change, or a new one. */
static int material_slot(g3d_scene *scene, const char *name)
{
    int index = g3d_scene_find_material(scene, name);
    if (index >= 0)
        return index;
    return check_new_name(name, -1) ? g3d_scene_add_material(scene, g3d_material_default(name)) : -1;
}

static bool load_map(g3d_session *session, const char *file, int *index)
{
    char *path;
    uint8_t *data;
    size_t size;
    if (!resolve_path(session, file, &path))
        return false;
    bool ok = g3d_read_file(path, &data, &size);
    free(path);
    if (!ok)
        return false;
    const char *slash = strrchr(file, '/'), *back = strrchr(file, '\\');
    slash = back > slash ? back : slash;
    char stem[G3D_NAME_MAX], name[G3D_NAME_MAX];
    snprintf(stem, sizeof stem, "%.40s", slash ? slash + 1 : file);
    char *dot = strrchr(stem, '.');
    if (dot && dot != stem)
        *dot = 0;
    snprintf(name, sizeof name, "%s", stem);
    for (int i = 2; g3d_scene_find_image(&session->scene, name) >= 0; i++)
        snprintf(name, sizeof name, "%.40s_%d", stem, i);
    g3d_image *image;
    ok = g3d_image_decode(data, size, name, &image);
    free(data);
    if (ok)
        *index = g3d_scene_add_image(&session->scene, image);
    return ok;
}

static bool run_material(g3d_session *session, const cJSON *c, cJSON *result)
{
    int index = material_slot(&session->scene, string(c, "name", ""));
    if (index < 0)
        return false;
    g3d_material m = session->scene.materials[index];
    const char *color = string(c, "color", NULL), *emissive = string(c, "emissive", NULL);
    float rgba[4];
    if (color) {
        parse_color(color, rgba);
        for (int i = 0; i < 4; i++)
            m.color[i] = i < 3 ? g3d_to_linear(rgba[i]) : rgba[i];
        if (rgba[3] < 1 && !get(c, "alpha"))
            m.alpha = G3D_BLEND;
    }
    if (emissive) {
        parse_color(emissive, rgba);
        for (int i = 0; i < 3; i++)
            m.emissive[i] = g3d_to_linear(rgba[i]);
    }
    m.metallic = number(c, "metallic", m.metallic);
    m.roughness = number(c, "roughness", m.roughness);
    m.double_sided = boolean(c, "double_sided", m.double_sided);
    if (get(c, "alpha"))
        m.alpha = (g3d_alpha)choice("opaque|cutout|blend", string(c, "alpha", "opaque"));
    static const char *const maps[G3D_MAP_COUNT] = { "color_map", "surface_map", "normal_map", "occlusion_map",
                                                     "emissive_map" };
    for (int i = 0; i < G3D_MAP_COUNT; i++)
        if (get(c, maps[i]) && !load_map(session, string(c, maps[i], ""), &m.maps[i]))
            return false;
    session->scene.materials[index] = m;
    cJSON_AddStringToObject(result, "material", m.name);
    if (m.metallic > 0.05f && m.metallic < 0.95f && m.maps[G3D_MAP_SURFACE] < 0)
        put_warning(result, "real surfaces are either metal (1) or not (0); %g looks unnatural", m.metallic);
    return true;
}

#define PATTERNS "rough|planks|bricks|metal|checker|gradient|bark|wood"

static g3d_surface read_surface(const cJSON *c, int seed)
{
    g3d_surface s = { 0 };
    s.pattern = (g3d_pattern)choice(PATTERNS, string(c, "pattern", "rough"));
    bool metal = s.pattern == G3D_METAL;
    static const int repeats[] = { 6, 5, 8, 2, 8, 1, 8, 2 };
    s.color = color_code(c, "color", metal ? "#9a9a98" : "#8d8272");
    s.color2 = color_code(c, "color2", metal ? "#5d4a3a" : "#4a4138");
    s.roughness = number(c, "roughness", metal ? 0.45f : 0.75f);
    s.metallic = number(c, "metallic", metal ? 1.0f : 0.0f);
    s.bump = number(c, "bump", 0.5f);
    s.repeat = integer(c, "repeat", repeats[s.pattern]);
    s.seed = integer(c, "seed", seed);
    s.patches = number(c, "patches", 0);
    s.patch_color = color_code(c, "patch_color", "#7a4526");
    s.height = number(c, "height", 1);
    return s;
}

/* Gives a material a set of images, which replace any of the same name. */
static int use_images(g3d_scene *scene, const char *name, g3d_image *images[G3D_SET_COUNT])
{
    int index = material_slot(scene, name), slots[G3D_SET_COUNT];
    for (int i = 0; i < G3D_SET_COUNT; i++) {
        slots[i] = index < 0 ? -1 : g3d_scene_find_image(scene, images[i]->name);
        if (index < 0) {
            g3d_image_release(images[i]);
        } else if (slots[i] >= 0) {
            g3d_image_release(scene->images[slots[i]]);
            scene->images[slots[i]] = images[i];
        } else {
            slots[i] = g3d_scene_add_image(scene, images[i]);
        }
    }
    if (index < 0)
        return -1;
    g3d_material *m = &scene->materials[index];
    m->maps[G3D_MAP_COLOR] = slots[G3D_SET_COLOR];
    m->maps[G3D_MAP_NORMAL] = slots[G3D_SET_NORMAL];
    m->maps[G3D_MAP_SURFACE] = m->maps[G3D_MAP_OCCLUSION] = slots[G3D_SET_SURFACE];
    m->metallic = m->roughness = 1; /* the images hold the values */
    for (int i = 0; i < 4; i++)
        m->color[i] = 1;
    return index;
}

static int surface_material(g3d_session *session, const char *name, const g3d_surface *surfaces, int count, int size)
{
    g3d_image *images[G3D_SET_COUNT];
    g3d_surface_images(name, surfaces, count, size, images);
    return use_images(&session->scene, name, images);
}

static bool power_of_two(int size) { return (size & (size - 1)) == 0 || g3d_fail("'size' must be 64, 128, 256, 512, 1024 or 2048"); }

static bool run_surface(g3d_session *session, const cJSON *c, cJSON *result)
{
    const char *name = string(c, "name", "");
    g3d_surface surface = read_surface(c, 1);
    if (!power_of_two(integer(c, "size", 512)) || surface_material(session, name, &surface, 1, integer(c, "size", 512)) < 0)
        return false;
    cJSON_AddStringToObject(result, "material", name);
    return true;
}

static bool check_parameters(const char *op, const cJSON *c, const char *where);

static bool run_trim_sheet(g3d_session *session, const cJSON *c, cJSON *result)
{
    const cJSON *strips = get(c, "strips"), *strip;
    const char *name = string(c, "name", "");
    int count = cJSON_GetArraySize(strips), size = integer(c, "size", 1024), used = 0;
    if (!cJSON_IsArray(strips) || count < 2 || count > 16)
        return g3d_fail("'strips' must be a list of 2 to 16 strips; for a single surface use 'surface'");
    if (!power_of_two(size))
        return false;
    if (g3d_scene_find_material(&session->scene, name) >= 0)
        return g3d_fail("the name '%s' is already used by a material", name);
    g3d_surface surfaces[16];
    float total = 0;
    cJSON_ArrayForEach(strip, strips)
    {
        char where[40];
        snprintf(where, sizeof where, "strip %d: ", used);
        if (!cJSON_IsObject(strip) || !check_parameters("strip", strip, where))
            return cJSON_IsObject(strip) ? false : g3d_fail("strip %d must be an object", used);
        surfaces[used] = read_surface(strip, used + 1);
        total += surfaces[used++].height;
    }
    for (int i = 0; i < count; i++)
        if (surfaces[i].height / total < 4 * G3D_STRIP_PADDING)
            return g3d_fail("strip '%s' is too thin; raise its 'height' to %.2g or more, or lower the others",
                            string(cJSON_GetArrayItem(strips, i), "name", ""),
                            4 * G3D_STRIP_PADDING * (total - surfaces[i].height) / (1 - 4 * G3D_STRIP_PADDING) + 0.005f);
    int material = surface_material(session, name, surfaces, count, size);
    if (material < 0)
        return false;
    cJSON_AddStringToObject(result, "material", name);
    cJSON *list = cJSON_AddArrayToObject(result, "strips");
    float top = 0;
    int i = 0;
    cJSON_ArrayForEach(strip, strips)
    {
        const char *strip_name = string(strip, "name", "");
        if (!check_new_name(strip_name, g3d_scene_find_strip(&session->scene, material, strip_name)))
            return false;
        g3d_strip entry = { .material = material };
        float share = surfaces[i++].height / total;
        snprintf(entry.name, sizeof entry.name, "%s", strip_name);
        entry.density = 1 / number(c, "covers", 1);
        entry.top = top + G3D_STRIP_PADDING;
        entry.bottom = top + share - G3D_STRIP_PADDING;
        top += share;
        g3d_scene_add_strip(&session->scene, entry);
        cJSON_AddItemToArray(list, cJSON_CreateString(strip_name));
    }
    return true;
}

/* The level direction that runs round the upright middle of the mesh. */
static g3d_vec3 around_y(const g3d_mesh *mesh, int f)
{
    g3d_vec3 up = g3d_v3(0, 1, 0), level = g3d_cross(up, g3d_face_normal(mesh, f));
    if (g3d_length(level) < 0.3f) {
        g3d_bounds bounds = g3d_mesh_bounds(mesh);
        g3d_vec3 middle = g3d_mul(g3d_add(bounds.min, bounds.max), 0.5f), sum = { 0, 0, 0 };
        for (int i = 0; i < mesh->faces[f].count; i++)
            sum = g3d_add(sum, mesh->verts[mesh->corners[mesh->faces[f].first + i].vertex]);
        level = g3d_cross(up, g3d_sub(g3d_mul(sum, 1.0f / (float)mesh->faces[f].count), middle));
        level.y = 0;
        /* A disc has no way round. */
        if (g3d_length(level) < 1e-6f)
            return g3d_v3(1, 0, 0);
    }
    return g3d_normalize(level);
}

static bool run_assign(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    const char *name = string(c, "material", ""), *strip_name = string(c, "strip", NULL);
    int material = g3d_scene_find_material(scene, name), strip = -1, faces = 0;
    if (material < 0)
        return g3d_fail("there is no material '%s'; make it with 'material', 'surface', 'cutout' or 'trim_sheet'", name);
    if (strip_name) {
        strip = g3d_scene_find_strip(scene, material, strip_name);
        if (strip < 0)
            return g3d_fail("material '%s' has no strip '%s'", name, strip_name);
    }
    g3d_vec3 along = { 0, 0, 0 };
    bool around = !strcmp(string(c, "along", ""), "around");
    if (get(c, "along") && !around) {
        int axis = string(c, "along", "x")[0] - 'x';
        along = g3d_v3(axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f);
    }
    bool *use;
    if (!find_objects(session, get(c, "object"), &use))
        return false;
    for (int i = 0; i < scene->object_count; i++) {
        if (!use[i])
            continue;
        g3d_mesh *mesh = &scene->objects[i].mesh;
        /* Painting is not an edit, so it leaves "last" as it was. */
        bool *last = g3d_alloc((size_t)mesh->face_count, sizeof *last);
        for (int f = 0; f < mesh->face_count; f++)
            last[f] = mesh->faces[f].selected;
        int count = select_faces(scene, &scene->objects[i], c);
        if (!count) {
            free(last);
            free(use);
            return false;
        }
        faces += count;
        for (int f = 0; f < mesh->face_count; f++) {
            g3d_face *face = &mesh->faces[f];
            if (face->selected) {
                face->material = material;
                face->strip = strip;
                face->along = around ? around_y(mesh, f) : along;
            }
            face->selected = last[f];
        }
        free(last);
        moved(mesh);
        if (strip >= 0)
            mesh->uv_valid = false;
    }
    free(use);
    cJSON_AddNumberToObject(result, "faces", faces);
    if (strip < 0)
        for (int i = 0; i < scene->strip_count; i++)
            if (scene->strips[i].material == material) {
                put_warning(result, "'%s' is a trim sheet; name a 'strip', or the faces will show all of them", name);
                break;
            }
    return true;
}

/* ---- See-through pieces ---- */

#define PLANTS "leaves|needles|grass"
#define CUTOUTS "leaves|needles|grass|cracks|stain|stripes|arrow"

static bool run_cutout(g3d_session *session, const cJSON *c, cJSON *result)
{
    static const char *const colors[][2] = { { "#3f6b26", "#8fae4a" }, { "#1f4427", "#4f7d3f" }, { "#3d6a22", "#a9b35a" },
                                             { "#171411", "#171411" }, { "#4a3524", "#2a1d14" }, { "#e0b020", "#1c1c1c" },
                                             { "#e8e6df", "#e8e6df" } };
    const char *name = string(c, "name", "");
    int pattern = choice(CUTOUTS, string(c, "pattern", "leaves")), size = integer(c, "size", pattern <= G3D_GRASS ? 512 : 256);
    if (!power_of_two(size))
        return false;
    g3d_cutout o = { .pattern = (g3d_cutout_pattern)pattern, .color = color_code(c, "color", colors[pattern][0]),
                     .roughness = number(c, "roughness", pattern <= G3D_GRASS ? 0.75f : 0.85f),
                     .wear = number(c, "wear", 0.4f), .seed = integer(c, "seed", 1) };
    /* One given colour is meant for the whole drawing. */
    o.color2 = get(c, "color") && !get(c, "color2") && pattern != G3D_STRIPES ? o.color : color_code(c, "color2", colors[pattern][1]);
    int other = get(c, "with") ? choice(PLANTS, string(c, "with", "leaves")) : pattern;
    if (get(c, "with")) {
        if (pattern > G3D_GRASS || other == pattern)
            return g3d_fail("'with' adds a second kind of plant; 'pattern' must be another one of " PLANTS);
        o.mixed = true;
        o.other = (g3d_cutout_pattern)other;
        o.other_color = color_code(c, "with_color", colors[other][0]);
        o.other_color2 = get(c, "with_color") && !get(c, "with_color2") ? o.other_color : color_code(c, "with_color2", colors[other][1]);
    } else if (get(c, "with_color") || get(c, "with_color2")) {
        return g3d_fail("'with_color' is for the second plant; name it in 'with'");
    }
    g3d_image *images[G3D_SET_COUNT];
    g3d_cutout_images(name, &o, size, images);
    int index = use_images(&session->scene, name, images);
    if (index < 0)
        return false;
    g3d_material *m = &session->scene.materials[index];
    m->alpha = pattern == G3D_CRACKS || pattern == G3D_STAIN ? G3D_BLEND : G3D_MASK;
    m->cells = g3d_cutout_cells(o.pattern);
    m->plants[0] = pattern <= G3D_GRASS ? pattern + 1 : 0;
    m->plants[1] = pattern <= G3D_GRASS ? other + 1 : 0;
    cJSON_AddStringToObject(result, "material", name);
    return true;
}

static int need_material(const g3d_scene *scene, const cJSON *c)
{
    int index = g3d_scene_find_material(scene, string(c, "material", ""));
    if (index < 0)
        g3d_fail("there is no material '%s'; make it with 'cutout', 'material' or 'trim_sheet'", string(c, "material", ""));
    return index;
}

static bool run_scatter(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    g3d_object *on = target(session, c);
    const char *name = string(c, "name", "");
    int material = on ? need_material(scene, c) : -1;
    if (material < 0 || !check_new_name(name, g3d_scene_find_object(scene, name)) || !select_faces(scene, on, c))
        return false;
    int cells = scene->materials[material].cells;
    g3d_scatter o = { .place = (g3d_card_place)choice("crown|stand|lie|branch", string(c, "place", "crown")), .material = material,
                      .cells = integer(c, "cells", cells ? cells : 1), .count = integer(c, "count", 1),
                      .seed = integer(c, "seed", 1), .size = number(c, "size", 1), .vary = number(c, "vary", 0.3f) };
    if (get(c, "plant")) {
        int plant = choice(PLANTS, string(c, "plant", "leaves")) + 1;
        const int *plants = scene->materials[material].plants;
        if (get(c, "cells") || (plants[0] != plant && plants[1] != plant))
            return g3d_fail("material '%s' has no %s; add them with 'with' in 'cutout'", scene->materials[material].name,
                            string(c, "plant", ""));
        if (plants[0] != plants[1]) {
            o.first = plants[0] == plant ? 0 : 2;
            o.last = o.first + 1;
        }
    }
    g3d_mesh cards = g3d_mesh_new();
    cards.uv_method = G3D_UV_IMPORTED;
    float empty = 0;
    if (!g3d_scatter_cards(scene, &on->mesh, &o, &cards, &empty)) {
        g3d_mesh_free(&cards);
        return false;
    }
    cards.uv_valid = true;
    int root = on->root;
    /* A crown's shape only says where the leaves go. */
    if (!boolean(c, "keep", o.place != G3D_CROWN && o.place != G3D_BRANCH))
        g3d_scene_remove_object(scene, (int)(on - scene->objects));
    g3d_object *object = g3d_scene_add_object(scene, name, cards);
    object->root = root;
    put_object(result, object);
    put_number(result, "empty_share", empty);
    return true;
}

static bool run_decal(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    g3d_object *on = target(session, c);
    const char *name = string(c, "name", "");
    int material = on ? need_material(scene, c) : -1;
    if (material < 0 || !check_new_name(name, g3d_scene_find_object(scene, name)))
        return false;
    float size[2];
    if (!numbers(get(c, "size"), size, 2) || size[0] < 1e-4f || size[1] < 1e-4f)
        return g3d_fail("'size' must be [width, height] in metres");
    g3d_vec3 direction = vector(c, "direction", g3d_v3(0, 0, 0));
    if (get(c, "direction") && g3d_length(direction) < 1e-6f)
        return g3d_fail("'direction' has no length");
    g3d_decal o = { .at = vector(c, "at", g3d_v3(0, 0, 0)), .direction = get(c, "direction") ? &direction : NULL,
                    .width = size[0], .height = size[1], .turn = number(c, "rotate", 0),
                    .depth = number(c, "depth", 0.5f * fmaxf(size[0], size[1])), .offset = number(c, "offset", 0.003f),
                    .uv_min = { 0, 0 }, .uv_max = { 1, 1 }, .material = material };
    const char *strip_name = string(c, "strip", NULL);
    if (strip_name) {
        int strip = g3d_scene_find_strip(scene, material, strip_name);
        if (strip < 0)
            return g3d_fail("material '%s' has no strip '%s'", scene->materials[material].name, strip_name);
        o.uv_min.y = scene->strips[strip].top;
        o.uv_max.y = scene->strips[strip].bottom;
        o.uv_max.x = (o.uv_max.y - o.uv_min.y) * size[0] / size[1];
    }
    g3d_mesh mesh = g3d_mesh_new();
    if (!g3d_lay_decal(&on->mesh, &o, &mesh)) {
        g3d_mesh_free(&mesh);
        return false;
    }
    mesh.uv_method = G3D_UV_IMPORTED;
    mesh.uv_valid = true;
    int root = on->root;
    g3d_object *object = g3d_scene_add_object(scene, name, mesh);
    object->root = root;
    put_object(result, object);
    return true;
}

/* ---- Skeletons ---- */

static int need_joint(const g3d_scene *scene, const char *name)
{
    int joint = g3d_scene_find_joint(scene, name);
    if (joint >= 0)
        return joint;
    char names[400] = "";
    for (int i = 0; i < scene->joint_count && strlen(names) < 300; i++)
        snprintf(names + strlen(names), sizeof names - strlen(names), "%s%s", i ? ", " : "", scene->joints[i].name);
    g3d_fail("there is no joint '%s'; %s%s", name, *names ? "the joints are: " : "make it with 'skeleton'", names);
    return -1;
}

/* The same name for the other side of the body, or false. */
static bool twin_name(const char *name, char out[G3D_NAME_MAX])
{
    size_t length = strlen(name);
    if (length < 3 || length >= G3D_NAME_MAX || name[length - 2] != '_' || (name[length - 1] != 'l' && name[length - 1] != 'r'))
        return false;
    memcpy(out, name, length + 1);
    out[length - 1] = name[length - 1] == 'l' ? 'r' : 'l';
    return true;
}

static bool put_joint(g3d_scene *scene, const char *name, const char *parent, g3d_vec3 at, const g3d_vec3 *tail, bool bone)
{
    g3d_joint joint = { .parent = -1, .at = at, .has_tail = tail != NULL, .bone = bone };
    if (tail)
        joint.tail = *tail;
    snprintf(joint.name, sizeof joint.name, "%s", name);
    int known = g3d_scene_find_joint(scene, name);
    if (parent) {
        joint.parent = need_joint(scene, parent);
        if (joint.parent < 0)
            return g3d_fail("joint '%s' has the parent '%s', which does not exist; list parents first", name, parent);
    }
    if (known >= 0) { /* moving it */
        if (parent && joint.parent != scene->joints[known].parent)
            return g3d_fail("joint '%s' already has another parent, which cannot be changed", name);
        joint.parent = scene->joints[known].parent;
        scene->joints[known] = joint;
        return true;
    }
    return check_new_name(name, -1) && g3d_scene_add_joint(scene, joint) >= 0;
}

static bool run_skeleton(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    const cJSON *joints = get(c, "joints"), *item;
    if (!cJSON_IsArray(joints) || !cJSON_GetArraySize(joints))
        return g3d_fail("'joints' must be a list of joints");
    int index = 0;
    cJSON_ArrayForEach(item, joints)
    {
        char where[40], twin[G3D_NAME_MAX], twin_parent[G3D_NAME_MAX];
        snprintf(where, sizeof where, "joint %d: ", index++);
        if (!cJSON_IsObject(item))
            return g3d_fail("%severy joint must be an object", where);
        if (!check_parameters("joint", item, where))
            return false;
        const char *name = string(item, "name", ""), *parent = string(item, "parent", NULL);
        g3d_vec3 at = vector(item, "at", g3d_v3(0, 0, 0)), tail = vector(item, "tail", at);
        bool bone = boolean(item, "bone", true), has_tail = get(item, "tail") != NULL;
        if (!put_joint(scene, name, parent, at, has_tail ? &tail : NULL, bone))
            return false;
        if (!boolean(item, "mirror", false))
            continue;
        if (!twin_name(name, twin))
            return g3d_fail("%s'mirror' needs a name that ends in _l or _r", where);
        at.x = -at.x;
        tail.x = -tail.x;
        if (parent && twin_name(parent, twin_parent) && g3d_scene_find_joint(scene, twin_parent) >= 0)
            parent = twin_parent;
        if (!put_joint(scene, twin, parent, at, has_tail ? &tail : NULL, bone))
            return false;
    }
    cJSON_AddNumberToObject(result, "joints", scene->joint_count);
    return true;
}

/* Reads "head" or {"neck": 0.3, "head": 0.7}. */
static bool read_shares(const g3d_scene *scene, const cJSON *weights, int root, g3d_skin *out)
{
    cJSON *single = NULL;
    if (cJSON_IsString(weights)) {
        single = cJSON_CreateObject();
        cJSON_AddNumberToObject(single, weights->valuestring, 1);
        weights = single;
    }
    const cJSON *item, *used[4] = { NULL, NULL, NULL, NULL };
    int count = 0;
    double total = 0;
    bool ok = cJSON_IsObject(weights) || g3d_fail("'weights' must be a joint, or an object like {\"neck\": 0.3, \"head\": 0.7}");
    cJSON_ArrayForEach(item, weights)
    {
        int joint = ok ? need_joint(scene, item->string) : -1;
        ok = ok && joint >= 0;
        ok = ok && (g3d_joint_is_under(scene, joint, root) || g3d_fail("joint '%s' belongs to another skeleton", item->string));
        ok = ok && ((cJSON_IsNumber(item) && item->valuedouble > 0 && item->valuedouble <= 1000) ||
                    g3d_fail("the weight of '%s' must be a number above 0", item->string));
        ok = ok && (count < 4 || g3d_fail("'weights' can name at most 4 joints"));
        if (!ok)
            break;
        int place = count++;
        for (; place && used[place - 1]->valuedouble < item->valuedouble; place--)
            used[place] = used[place - 1];
        used[place] = item;
        total += item->valuedouble;
    }
    ok = ok && (count || g3d_fail("'weights' names no joint"));
    int left = 255;
    for (int k = 3; k >= 0 && ok; k--) {
        int share = k >= count ? 0 : k ? (int)(255 * used[k]->valuedouble / total + 0.25) : left;
        out->weight[k] = (uint8_t)share;
        out->joint[k] = share ? (uint8_t)g3d_scene_find_joint(scene, used[k]->string) : 0;
        left -= share;
    }
    cJSON_Delete(single);
    return ok;
}

/* The skeleton a command is about: the only one, or the one named in 'root'. */
static bool need_root(const g3d_scene *scene, const cJSON *c, int *out)
{
    int root = -1, roots = 0;
    if (!scene->joint_count)
        return g3d_fail("there are no joints yet; make them with 'skeleton'");
    for (int j = 0; j < scene->joint_count; j++)
        if (scene->joints[j].parent < 0) {
            root = j;
            roots++;
        }
    if (get(c, "root")) {
        root = need_joint(scene, string(c, "root", ""));
        if (root < 0)
            return false;
        if (scene->joints[root].parent >= 0)
            return g3d_fail("'%s' is not the first joint of a skeleton; it has a parent", scene->joints[root].name);
    } else if (roots > 1) {
        return g3d_fail("there are %d skeletons; name the first joint of one in 'root'", roots);
    }
    *out = root;
    return true;
}

static bool run_attach(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    int root;
    if (!need_root(scene, c, &root))
        return false;
    const cJSON *weights = get(c, "weights");
    g3d_skin shares = { { 0 }, { 0 } };
    if (weights && !read_shares(scene, weights, root, &shares))
        return false;
    bool *use;
    if (!find_objects(session, get(c, "object"), &use))
        return false;
    int *moves = g3d_alloc((size_t)scene->joint_count, sizeof *moves);
    bool ok = true;
    for (int i = 0; i < scene->object_count && ok; i++) {
        if (!use[i])
            continue;
        g3d_object *object = &scene->objects[i];
        g3d_mesh *mesh = &object->mesh;
        /* Weights from another skeleton mean nothing here. */
        if (object->root != root && mesh->skin)
            memset(mesh->skin, 0, (size_t)mesh->vert_count * sizeof *mesh->skin);
        object->root = root;
        object->softness = number(c, "softness", object->softness);
        if (weights || get(c, "select")) {
            bool *last = g3d_alloc((size_t)mesh->face_count, sizeof *last);
            for (int f = 0; f < mesh->face_count; f++)
                last[f] = mesh->faces[f].selected;
            ok = select_faces(scene, object, c) > 0;
            g3d_mesh_need_skin(mesh);
            for (int f = 0; f < mesh->face_count; f++) {
                for (int k = 0; ok && mesh->faces[f].selected && k < mesh->faces[f].count; k++)
                    mesh->skin[mesh->corners[mesh->faces[f].first + k].vertex] = shares;
                mesh->faces[f].selected = last[f];
            }
            free(last);
        }
        g3d_skin *skin = g3d_skin_object(scene, object);
        for (int v = 0; v < mesh->vert_count; v++)
            moves[skin[v].joint[0]]++;
        free(skin);
    }
    free(use);
    if (ok) {
        /* How many vertices follow each joint most, which shows mistakes early. */
        cJSON *list = cJSON_AddObjectToObject(result, "vertices");
        for (int j = 0; j < scene->joint_count; j++)
            if (moves[j])
                cJSON_AddNumberToObject(list, scene->joints[j].name, moves[j]);
    }
    free(moves);
    return ok;
}

/* ---- Animation ---- */

#define MOTIONS "idle|walk|run|bob|spin|open|close"
enum { BOB = 3, SPIN, OPEN, CLOSE };

/* Largest side of what a skeleton moves, to judge distances by. */
static float skeleton_size(const g3d_scene *scene, int root)
{
    g3d_bounds bounds = g3d_bounds_empty();
    g3d_bounds_add(&bounds, scene->joints[root].at);
    for (int j = 0; j < scene->joint_count; j++)
        if (g3d_joint_is_under(scene, j, root))
            g3d_bounds_add(&bounds, scene->joints[j].at);
    for (int o = 0; o < scene->object_count; o++)
        if (scene->objects[o].root == root && scene->objects[o].mesh.vert_count) {
            g3d_bounds own = g3d_mesh_bounds(&scene->objects[o].mesh);
            g3d_bounds_add(&bounds, own.min);
            g3d_bounds_add(&bounds, own.max);
        }
    g3d_vec3 size = g3d_sub(bounds.max, bounds.min);
    return fmaxf(fmaxf(size.x, size.y), fmaxf(size.z, 1e-4f));
}

/* What one joint does in a list of keys, turned into frames. */
static bool read_channel(const g3d_scene *scene, const cJSON *keys, int joint, g3d_channel channel, bool linear, g3d_clip *clip)
{
    static const char *const names[] = { "pose", "move", "scale" };
    int total = cJSON_GetArraySize(keys), count = 0;
    float *times = g3d_alloc((size_t)total + 1, sizeof *times), *values = g3d_alloc(3 * ((size_t)total + 1), sizeof *values);
    const cJSON *key;
    bool ok = true;
    cJSON_ArrayForEach(key, keys)
    {
        const cJSON *value = get(get(key, names[channel]), scene->joints[joint].name);
        float v[3] = { 0, 0, 0 };
        if (!value)
            continue;
        if (channel == G3D_SCALE && cJSON_IsNumber(value) && fabs(value->valuedouble) < 1e6)
            v[0] = v[1] = v[2] = (float)value->valuedouble;
        else if (!numbers(value, v, 3))
            ok = g3d_fail("at %g seconds, the %s of '%s' must be [x, y, z]%s", number(key, "time", 0), names[channel], scene->joints[joint].name,
                          channel == G3D_TURN ? " in degrees" : channel == G3D_MOVE ? " in metres" : " or one number");
        if (ok && channel == G3D_SCALE && !(v[0] > 0 && v[1] > 0 && v[2] > 0))
            ok = g3d_fail("the scale of '%s' must be above 0; use 0.001 to make it vanish", scene->joints[joint].name);
        if (!ok)
            break;
        times[count] = number(key, "time", 0);
        for (int i = 0; i < 3; i++)
            values[i * (total + 1) + count] = v[i];
        count++;
    }
    if (ok && count) {
        /* A loop goes on from the last key to the first one. */
        bool closed = clip->loop && count > 1 && times[count - 1] < times[0] + clip->length * 0.9999f;
        if (closed) {
            times[count] = times[0] + clip->length;
            for (int i = 0; i < 3; i++)
                values[i * (total + 1) + count] = values[i * (total + 1)];
            count++;
        }
        /* Frames that also hit every key. */
        float *stops = g3d_alloc((size_t)count + 2, sizeof *stops);
        int stop_count = 0;
        stops[stop_count++] = 0;
        for (int k = 0; k < count; k++)
            if (times[k] > stops[stop_count - 1] + 1e-5f && times[k] < clip->length - 1e-5f)
                stops[stop_count++] = times[k];
        stops[stop_count++] = clip->length;
        g3d_clip_drop_track(clip, joint, channel);
        for (int s = 0; s + 1 < stop_count; s++) {
            float span = stops[s + 1] - stops[s], turned = 0;
            for (int k = 0; k + 1 < count; k++)
                for (int i = 0; i < 3 && channel == G3D_TURN; i++) {
                    const float *v = values + i * (total + 1) + k;
                    turned = fmaxf(turned, fabsf(v[1] - v[0]) / (times[k + 1] - times[k]) * span);
                }
            int steps = (int)ceilf(fminf(fmaxf(span * G3D_FRAMES_PER_SECOND, turned / 45), 4000));
            steps = count == 1 || steps < 1 ? 1 : steps;
            for (int i = 0; i <= steps; i++) {
                if (i == steps && s + 2 < stop_count)
                    break; /* the next piece starts with it */
                float time = i == steps ? stops[s + 1] : stops[s] + span * (float)i / (float)steps, out[3];
                float at = clip->loop && time < times[0] ? time + clip->length : time;
                for (int a = 0; a < 3; a++) {
                    const float *v = values + a * (total + 1);
                    int k = 0;
                    while (k + 2 < count && times[k + 1] < at)
                        k++;
                    if (linear && count > 1)
                        out[a] = v[k] + (v[k + 1] - v[k]) * g3d_clamp((at - times[k]) / (times[k + 1] - times[k]), 0, 1);
                    else
                        out[a] = g3d_curve(times, v, count, clip->loop ? clip->length : 0, at);
                }
                if (channel == G3D_TURN)
                    g3d_clip_turn(clip, joint, time, g3d_quat_from_degrees(g3d_v3(out[0], out[1], out[2])));
                else
                    g3d_clip_key(clip, joint, channel, time, out);
            }
        }
        free(stops);
    }
    free(times);
    free(values);
    return ok;
}

static bool read_keys(const g3d_scene *scene, const cJSON *keys, int root, bool linear, g3d_clip *clip)
{
    static const char *const names[] = { "pose", "move", "scale" };
    const cJSON *key, *item;
    float last = -1;
    int index = 0;
    bool any = false, *used = g3d_alloc((size_t)scene->joint_count * G3D_CHANNEL_COUNT, sizeof *used), ok = true;
    cJSON_ArrayForEach(key, keys)
    {
        char where[40];
        snprintf(where, sizeof where, "key %d: ", index++);
        ok = ok && (cJSON_IsObject(key) || g3d_fail("%severy key must be an object", where)) && check_parameters("key", key, where);
        if (!ok)
            break;
        float time = number(key, "time", 0);
        ok = (time > last + 1e-4f || g3d_fail("%skeys must be in order of 'time'", where)) &&
             (time <= clip->length * 1.0001f || g3d_fail("%s'time' is after the end, which is at %g seconds", where, clip->length));
        last = time;
        for (int channel = 0; channel < G3D_CHANNEL_COUNT && ok; channel++) {
            const cJSON *values = get(key, names[channel]);
            if (values && !cJSON_IsObject(values))
                ok = g3d_fail("%s'%s' must be an object like {\"knee_l\": [40, 0, 0]}", where, names[channel]);
            for (item = ok && values ? values->child : NULL; item && ok; item = item->next) {
                int joint = need_joint(scene, item->string);
                ok = joint >= 0 && (g3d_joint_is_under(scene, joint, root) ||
                                    g3d_fail("joint '%s' belongs to another skeleton", item->string));
                if (ok)
                    any = used[joint * G3D_CHANNEL_COUNT + channel] = true;
            }
        }
    }
    ok = ok && (any || g3d_fail("the keys move no joint; give each a 'pose', 'move' or 'scale'"));
    for (int j = 0; j < scene->joint_count; j++)
        for (int channel = 0; channel < G3D_CHANNEL_COUNT; channel++)
            if (ok && used[j * G3D_CHANNEL_COUNT + channel])
                ok = read_channel(scene, keys, j, (g3d_channel)channel, linear, clip);
    free(used);
    return ok;
}

static bool make_motion(const g3d_scene *scene, const cJSON *c, int motion, int root, g3d_clip *clip, cJSON *result)
{
    if (motion < BOB) {
        int roles[G3D_ROLE_COUNT];
        const cJSON *item;
        g3d_find_roles(scene, root, roles);
        cJSON_ArrayForEach(item, get(c, "joints"))
        {
            int role = 0;
            while (role < G3D_ROLE_COUNT && item->string && strcmp(g3d_role_names[role], item->string))
                role++;
            if (role == G3D_ROLE_COUNT || !cJSON_IsString(item))
                return g3d_fail("'joints' must be like {\"leg_l\": \"your joint\"}, with these on the left: hips, spine, chest, neck, "
                                "head, and arm, elbow, hand, leg, knee, foot ending in _l or _r");
            roles[role] = need_joint(scene, item->valuestring);
            if (roles[role] < 0)
                return false;
            if (!g3d_joint_is_under(scene, roles[role], root))
                return g3d_fail("joint '%s' belongs to another skeleton", item->valuestring);
        }
        float stride = number(c, "stride", 0);
        if (!g3d_make_gait(scene, root, roles, (g3d_gait)motion, &clip->length, &stride, clip))
            return false;
        if (motion) /* so that the game can move it without the feet sliding */
            put_number(result, "metres_per_second", stride / clip->length);
        return true;
    }
    int joint = get(c, "joint") ? need_joint(scene, string(c, "joint", "")) : root;
    if (joint < 0)
        return false;
    if (!g3d_joint_is_under(scene, joint, root))
        return g3d_fail("joint '%s' belongs to another skeleton", scene->joints[joint].name);
    if (motion >= OPEN && !get(c, "joint"))
        return g3d_fail("'open' and 'close' need the 'joint' that turns, placed at the hinge");
    int axis = axis_of(c, motion >= OPEN ? "x" : "y");
    g3d_vec3 along = g3d_v3(axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f);
    float angle = number(c, "angle", motion == SPIN ? 360.0f : 90.0f);
    float amount = number(c, "amount", 0.05f * skeleton_size(scene, root));
    clip->length = clip->length > 0 ? clip->length : motion >= OPEN ? 0.8f : 2;
    clip->loop = motion < OPEN;
    int frames = (int)ceilf(fmaxf(clip->length * G3D_FRAMES_PER_SECOND, motion == SPIN ? fabsf(angle) / 45 : 8));
    for (int i = 0; i <= frames; i++) {
        float t = (float)i / (float)frames, ease = t * t * (3 - 2 * t);
        if (motion == BOB)
            g3d_clip_move(clip, joint, t * clip->length, g3d_mul(along, amount * sinf(2 * G3D_PI * t)));
        else
            g3d_clip_turn(clip, joint, t * clip->length,
                          g3d_quat_from_degrees(g3d_mul(along, angle * (motion == SPIN ? t : motion == OPEN ? ease : 1 - ease))));
    }
    return true;
}

static bool run_animate(g3d_session *session, const cJSON *c, cJSON *result)
{
    /* Which motions take a parameter, by their place in MOTIONS. */
    static const struct { const char *name; int motions; const char *text; } only[] = {
        { "stride", 1 << G3D_WALK | 1 << G3D_RUN, "walk and run" }, { "joints", 1 << G3D_IDLE | 1 << G3D_WALK | 1 << G3D_RUN, "idle, walk and run" },
        { "joint", 1 << BOB | 1 << SPIN | 1 << OPEN | 1 << CLOSE, "bob, spin, open and close" },
        { "axis", 1 << BOB | 1 << SPIN | 1 << OPEN | 1 << CLOSE, "bob, spin, open and close" },
        { "angle", 1 << SPIN | 1 << OPEN | 1 << CLOSE, "spin, open and close" }, { "amount", 1 << BOB, "bob" } };
    g3d_scene *scene = &session->scene;
    const cJSON *keys = get(c, "keys");
    int root, motion = get(c, "motion") ? choice(MOTIONS, string(c, "motion", "")) : -1, count = cJSON_GetArraySize(keys);
    if (!need_root(scene, c, &root) || !check_new_name(string(c, "name", ""), -1))
        return false;
    if (motion < 0 && !keys)
        return g3d_fail("give a ready-made 'motion', or your own 'keys', or both");
    if (keys && (!cJSON_IsArray(keys) || !count || count > 1000))
        return g3d_fail("'keys' must be a list of 1 to 1000 keys, like {\"time\": 0.5, \"pose\": {\"knee_l\": [40, 0, 0]}}");
    for (size_t i = 0; i < sizeof only / sizeof *only; i++)
        if (get(c, only[i].name) && (motion < 0 || !(only[i].motions & 1 << motion)))
            return g3d_fail("'%s' is only for the motions %s", only[i].name, only[i].text);

    g3d_clip clip = { .length = number(c, "length", 0) };
    snprintf(clip.name, sizeof clip.name, "%s", string(c, "name", ""));
    bool ok = motion < 0 || make_motion(scene, c, motion, root, &clip, result);
    clip.loop = boolean(c, "loop", clip.loop);
    if (ok && clip.length <= 0) {
        const cJSON *last = cJSON_GetArrayItem(keys, count - 1), *time = get(last, "time");
        clip.length = cJSON_IsNumber(time) ? (float)time->valuedouble : 0;
        ok = clip.length > 0.001f || g3d_fail("give the 'length' of the clip in seconds, or a key with a later 'time'");
    }
    ok = ok && (!keys || read_keys(scene, keys, root, !strcmp(string(c, "blend", "smooth"), "linear"), &clip));
    if (!ok) {
        g3d_clip_free(&clip);
        return false;
    }
    put_number(result, "seconds", clip.length);
    cJSON_AddBoolToObject(result, "loop", clip.loop);
    float jump = clip.loop ? g3d_clip_jump(scene, &clip) : 0;
    if (jump > 0.01f * skeleton_size(scene, root))
        put_warning(result, "the loop jumps by %.3g metres from its end to its start; make the last key like the first, or leave it out", jump);
    g3d_scene_put_clip(scene, clip);
    return true;
}

/* ---- Baking ---- */

static bool run_shadow(g3d_session *session, const cJSON *c, cJSON *result)
{
    session->scene.shadow = number(c, "strength", 0.7f);
    session->scene.shadow_reach = number(c, "reach", 0.3f);
    put_number(result, "strength", session->scene.shadow);
    return true;
}

static bool run_bake(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    g3d_object *object = target(session, c);
    const char *name = string(c, "name", "");
    if (!object || !check_new_name(name, g3d_scene_find_material(scene, name)) || !power_of_two(integer(c, "size", 1024)))
        return false;
    if (g3d_mesh_has_cards(&object->mesh))
        return g3d_fail("'%s' has leaves or decals on it; bake the solid shape first, and add those afterwards", object->name);
    int low_index = (int)(object - scene->objects);
    bool *use = NULL;
    if (get(c, "from") && !find_objects(session, get(c, "from"), &use))
        return false;
    if (use && use[low_index]) {
        free(use);
        return g3d_fail("'from' cannot include the object itself; leave 'from' out to bake the object's own materials");
    }
    bool own = !use;
    if (own) {
        use = g3d_alloc((size_t)scene->object_count, sizeof *use);
        use[low_index] = true;
    }
    g3d_bounds bounds = g3d_mesh_bounds(&object->mesh);
    float size = g3d_length(g3d_sub(bounds.max, bounds.min));
    g3d_bake_options o = { .size = integer(c, "size", 1024), .samples = integer(c, "samples", 32),
                           .distance = number(c, "distance", size * (own ? 0.002f : 0.03f)),
                           .shadow = number(c, "shadow", 0.8f), .shadow_reach = number(c, "reach", 0.2f * size),
                           .wear = number(c, "wear", 0), .dirt = number(c, "dirt", 0),
                           .edge = number(c, "edge", 0.012f * size), .own_wear_color = !get(c, "wear_color"),
                           .wear_color = color_code(c, "wear_color", "#808080"),
                           .dirt_color = color_code(c, "dirt_color", "#2b2118"),
                           .wear_metallic = number(c, "wear_metallic", 0),
                           .wear_roughness = number(c, "wear_roughness", 0.6f), .seed = integer(c, "seed", 1) };
    /* The shadows go into the texture, so they must not be counted twice. */
    float shadow = scene->shadow;
    scene->shadow = 0;
    const char *glow = NULL, *clear = NULL;
    for (int i = 0; i < scene->object_count; i++)
        for (int f = 0; use[i] && f < scene->objects[i].mesh.face_count; f++) {
            int m = scene->objects[i].mesh.faces[f].material;
            if (m < 0)
                continue;
            const g3d_material *material = &scene->materials[m];
            if (material->emissive[0] + material->emissive[1] + material->emissive[2] > 0)
                glow = material->name;
            if (material->alpha != G3D_OPAQUE)
                clear = material->name;
        }
    if (glow)
        put_warning(result, "'%s' glows, which is not baked; keep the glowing faces in an object of their own", glow);
    if (clear)
        put_warning(result, "'%s' is see-through, but is baked solid; lay such decals on after baking", clear);
    g3d_model high = g3d_model_new(scene, use);
    use = memset(use, 0, (size_t)scene->object_count * sizeof *use);
    use[low_index] = true;
    g3d_mesh *mesh = &object->mesh;
    for (int f = 0; f < mesh->face_count; f++) {
        mesh->faces[f].material = -1;
        mesh->faces[f].strip = -1;
    }
    mesh->uv_method = G3D_UV_SMART;
    mesh->uv_valid = false;
    g3d_model low = g3d_model_new(scene, use);
    for (int i = 0; i < low.part_count; i++)
        g3d_part_tangents(&low.parts[i]);
    g3d_image *images[G3D_SET_COUNT];
    float missed;
    g3d_bake(scene, &low, &high, &o, name, images, &missed);
    g3d_model_free(&low);
    g3d_model_free(&high);
    free(use);
    scene->shadow = shadow;
    int material = use_images(scene, name, images);
    if (material < 0)
        return false;
    for (int f = 0; f < mesh->face_count; f++)
        mesh->faces[f].material = material;
    /* From here on the texture belongs to exactly these UVs. */
    mesh->uv_method = G3D_UV_IMPORTED;
    cJSON_AddStringToObject(result, "material", name);
    put_number(result, "pixels_per_metre", mesh_density(scene, mesh));
    if (missed > 0.02f)
        put_warning(result, "%.0f%% of the surface found no detail within %.3g m; raise 'distance' or move the shapes "
                            "closer together", 100 * missed, o.distance);
    return true;
}

/* ---- Looking ---- */

static bool run_inspect(g3d_session *session, const cJSON *c, cJSON *result)
{
    g3d_scene *scene = &session->scene;
    cJSON *objects = cJSON_AddArrayToObject(result, "objects");
    bool *use = NULL;
    if (scene->object_count && !find_objects(session, get(c, "object"), &use))
        return false;
    int triangles = 0;
    double least = 0, most = 0;
    for (int i = 0; i < scene->object_count; i++) {
        if (!use[i])
            continue;
        g3d_mesh *mesh = &scene->objects[i].mesh;
        g3d_mesh_update_uv(mesh, scene->strips);
        cJSON *entry = cJSON_CreateObject(), *problems = cJSON_CreateArray();
        cJSON_AddItemToArray(objects, entry);
        put_object(entry, &scene->objects[i]);
        int flat;
        g3d_check check = check_solid(mesh, &flat);
        triangles += g3d_mesh_triangles(mesh);
        bool closed = flat < mesh->face_count && !check.open_edges && !check.bad_edges;
        cJSON_AddBoolToObject(entry, "closed", closed);
        cJSON_AddNumberToObject(entry, "pieces", check.pieces);
        if (closed)
            put_number(entry, "volume", check.volume);
        char text[200];
        if (check.bad_edges) {
            snprintf(text, sizeof text, "%d edges are shared by faces that disagree or overlap", check.bad_edges);
            cJSON_AddItemToArray(problems, cJSON_CreateString(text));
        }
        if (check.open_edges) {
            /* Hidden faces are often removed on purpose. */
            snprintf(text, sizeof text, "%d open edges; fine where other parts hide them, elsewhere the inside shows",
                     check.open_edges);
            cJSON_AddStringToObject(entry, "note", text);
        }
        if (check.degenerate_faces) {
            snprintf(text, sizeof text, "%d faces have no area", check.degenerate_faces);
            cJSON_AddItemToArray(problems, cJSON_CreateString(text));
        }
        if (closed && check.volume < 0)
            cJSON_AddItemToArray(problems, cJSON_CreateString("inside out; use 'flip'"));
        int bare = 0;
        bool *seen = g3d_alloc((size_t)scene->material_count, sizeof *seen);
        for (int f = 0; f < mesh->face_count; f++) {
            if (mesh->faces[f].material < 0)
                bare++;
            else
                seen[mesh->faces[f].material] = true;
        }
        if (scene->objects[i].root >= 0)
            cJSON_AddStringToObject(entry, "skeleton", scene->joints[scene->objects[i].root].name);
        cJSON *materials = cJSON_AddArrayToObject(entry, "materials");
        for (int m = 0; m < scene->material_count; m++)
            if (seen[m])
                cJSON_AddItemToArray(materials, cJSON_CreateString(scene->materials[m].name));
        free(seen);
        if (bare) {
            snprintf(text, sizeof text, "%d faces have no material", bare);
            cJSON_AddItemToArray(problems, cJSON_CreateString(text));
        }
        double density = mesh_density(scene, mesh);
        if (density > 0) {
            put_number(entry, "pixels_per_metre", density);
            least = least > 0 ? fmin(least, density) : density;
            most = fmax(most, density);
        }
        cJSON_AddItemToObject(entry, "problems", problems);
        if (!boolean(c, "faces", false))
            continue;
        cJSON *list = cJSON_AddArrayToObject(entry, "face_list");
        for (int f = 0; f < mesh->face_count && f < 200; f++) {
            cJSON *face = cJSON_CreateObject();
            cJSON_AddNumberToObject(face, "id", f);
            put_vector(face, "center", g3d_face_center(mesh, f));
            put_vector(face, "normal", g3d_face_normal(mesh, f));
            put_number(face, "area", g3d_length(g3d_face_area_normal(mesh, f)) / 2);
            cJSON_AddItemToArray(list, face);
        }
        if (mesh->face_count > 200)
            put_warning(result, "'%s' has %d faces; only the first 200 are listed", scene->objects[i].name,
                        mesh->face_count);
    }
    free(use);
    if (most > 2.5 * least)
        put_warning(result, "textures are %.1f times sharper on some objects than on others; see 'pixels_per_metre', and "
                            "render with mode density", most / least);
    if (scene->joint_count) {
        cJSON *joints = cJSON_AddArrayToObject(result, "joints");
        for (int j = 0; j < scene->joint_count; j++) {
            const g3d_joint *joint = &scene->joints[j];
            cJSON *entry = cJSON_CreateObject();
            cJSON_AddStringToObject(entry, "name", joint->name);
            if (joint->parent >= 0)
                cJSON_AddStringToObject(entry, "parent", scene->joints[joint->parent].name);
            put_vector(entry, "at", joint->at);
            cJSON_AddItemToArray(joints, entry);
        }
    }
    if (scene->clip_count) {
        cJSON *clips = cJSON_AddArrayToObject(result, "clips");
        for (int i = 0; i < scene->clip_count; i++) {
            cJSON *entry = cJSON_CreateObject();
            cJSON_AddStringToObject(entry, "name", scene->clips[i].name);
            put_number(entry, "seconds", scene->clips[i].length);
            cJSON_AddBoolToObject(entry, "loop", scene->clips[i].loop);
            cJSON_AddItemToArray(clips, entry);
        }
    }
    cJSON_AddNumberToObject(result, "triangles", triangles);
    cJSON *names = cJSON_AddArrayToObject(result, "materials");
    for (int m = 0; m < scene->material_count; m++)
        cJSON_AddItemToArray(names, cJSON_CreateString(scene->materials[m].name));
    return true;
}

/* All collision shapes for the chosen objects: 0 none, 1 hull, 2 box, 3 one hull each. */
static bool make_collisions(const g3d_scene *scene, const bool *use, int type, bool fallback, g3d_mesh **out,
                            int *out_count, cJSON *result)
{
    g3d_mesh *list = g3d_alloc((size_t)scene->object_count + 1, sizeof *list);
    g3d_vec3 *points = NULL;
    int count = 0, point_count = 0, capacity = 0;
    bool ok = true, solid = false;
    for (int i = 0; i < scene->object_count; i++)
        for (int f = 0; use[i] && f < scene->objects[i].mesh.face_count; f++)
            solid = solid || !scene->objects[i].mesh.faces[f].card;
    for (int i = 0; type && ok && i < scene->object_count; i++) {
        const g3d_mesh *mesh = &scene->objects[i].mesh;
        if (use[i]) {
            /* Players walk through leaves, but bump into the trunk. */
            bool *hard = g3d_alloc((size_t)mesh->vert_count, sizeof *hard);
            for (int f = 0; f < mesh->face_count; f++)
                for (int k = 0; k < mesh->faces[f].count && !(solid && mesh->faces[f].card); k++)
                    hard[mesh->corners[mesh->faces[f].first + k].vertex] = true;
            G3D_RESERVE(points, capacity, point_count + mesh->vert_count);
            for (int v = 0; v < mesh->vert_count; v++)
                if (hard[v])
                    points[point_count++] = mesh->verts[v];
            free(hard);
        }
        if (!point_count || (type != 3 && i + 1 < scene->object_count))
            continue;
        list[count] = g3d_mesh_new();
        bool hull = type != 2 && g3d_convex_hull(points, point_count, &list[count]);
        if (type != 2 && !hull && !fallback)
            ok = false;
        if (!hull && ok) {
            if (type != 2)
                put_warning(result, "the shape is flat, so its collision is a thin box");
            g3d_bounds b = g3d_bounds_empty();
            for (int p = 0; p < point_count; p++)
                g3d_bounds_add(&b, points[p]);
            g3d_vec3 size = g3d_sub(b.max, b.min), center = g3d_mul(g3d_add(b.min, b.max), 0.5f);
            g3d_shape_box(&list[count], g3d_v3(fmaxf(size.x, 0.01f), fmaxf(size.y, 0.01f), fmaxf(size.z, 0.01f)));
            for (int v = 0; v < 8; v++)
                list[count].verts[v] = g3d_add(list[count].verts[v], center);
        }
        count++;
        point_count = 0;
    }
    free(points);
    if (!ok) {
        for (int i = 0; i < count; i++)
            g3d_mesh_free(&list[i]);
        free(list);
        return false;
    }
    *out = list;
    *out_count = count;
    return true;
}

#define LOD_ERROR(level) (0.01f * (float)(1 << (level)))

/* The nearest version, within the triangle limit. */
static g3d_model make_model(g3d_scene *scene, const bool *use, int limit, cJSON *result)
{
    g3d_model model = g3d_model_new(scene, use);
    g3d_model_optimize(&model);
    int triangles = g3d_model_triangles(&model);
    if (triangles <= limit)
        return model;
    float error;
    g3d_model smaller = g3d_model_reduced(scene, use, limit, 1.0f, &error);
    g3d_model_free(&model);
    put_warning(result, "reduced from %d to %d triangles to meet the limit of %d (shape changed by %.1f%%)", triangles,
                g3d_model_triangles(&smaller), limit, 100 * error);
    if (g3d_model_triangles(&smaller) > limit)
        put_warning(result, "still above the triangle limit; simplify the shape or use fewer separate pieces");
    return smaller;
}

static g3d_model make_lod(g3d_scene *scene, const bool *use, const g3d_model *nearest, int level)
{
    return g3d_model_reduced(scene, use, g3d_model_triangles(nearest) >> level, LOD_ERROR(level), NULL);
}

/* Adds the picture that stands in for the model far away to the scene. */
static g3d_model make_far(g3d_scene *scene, const g3d_model *model, const char *name, int size)
{
    char label[G3D_NAME_MAX];
    snprintf(label, sizeof label, "%.50s_far", name);
    for (int i = 2; g3d_scene_find_material(scene, label) >= 0; i++)
        snprintf(label, sizeof label, "%.40s_far%d", name, i);
    return g3d_far_picture(scene, model, label, size);
}

/* Reports how much of each see-through material is drawn for nothing. */
static void put_empty(const g3d_scene *scene, const g3d_model *model, cJSON *result)
{
    cJSON *list = NULL;
    for (int p = 0; p < model->part_count; p++) {
        const g3d_part *part = &model->parts[p];
        const g3d_material *m = part->material >= 0 ? &scene->materials[part->material] : NULL;
        if (!m || m->alpha == G3D_OPAQUE || m->maps[G3D_MAP_COLOR] < 0)
            continue;
        g3d_vec2 *uvs = g3d_alloc((size_t)part->index_count, sizeof *uvs);
        for (int i = 0; i < part->index_count; i++)
            uvs[i] = part->vertices[part->indices[i]].uv;
        float empty = g3d_empty_share(scene->images[m->maps[G3D_MAP_COLOR]], m->alpha == G3D_MASK ? m->alpha_cutoff : 0.05f,
                                      uvs, part->index_count / 3);
        free(uvs);
        list = list ? list : cJSON_AddArrayToObject(result, "see_through");
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddStringToObject(entry, "material", m->name);
        put_number(entry, "empty_share", empty);
        cJSON_AddItemToArray(list, entry);
        /* A few large pieces, like a crack on a wall, cost little. */
        if (empty > 0.65f && part->index_count > 60)
            put_warning(result, "%.0f%% of the area drawn with '%s' is empty, which costs phones as much as if it were not",
                        100 * empty, m->name);
    }
}

/* The skeleton that moves the chosen objects, or -1. */
static bool find_skeleton(const g3d_scene *scene, const bool *use, int *root)
{
    *root = -1;
    for (int o = 0; o < scene->object_count; o++) {
        int own = scene->objects[o].root;
        if (!use[o] || own < 0)
            continue;
        if (*root >= 0 && *root != own)
            return g3d_fail("the objects follow two skeletons, '%s' and '%s'; handle them one at a time",
                            scene->joints[*root].name, scene->joints[own].name);
        *root = own;
    }
    return true;
}

static bool read_pose(const g3d_scene *scene, const cJSON *pose, g3d_pose *out)
{
    const cJSON *item;
    if (pose && !cJSON_IsObject(pose))
        return g3d_fail("'pose' must be an object like {\"knee_l\": [40, 0, 0]}");
    cJSON_ArrayForEach(item, pose)
    {
        int joint = need_joint(scene, item->string);
        float angles[3];
        if (joint < 0)
            return false;
        if (!numbers(item, angles, 3))
            return g3d_fail("the pose of '%s' must be [x, y, z] in degrees", item->string);
        out[joint].turn = g3d_quat_from_degrees(g3d_v3(angles[0], angles[1], angles[2]));
    }
    return true;
}

enum { MAX_MOMENTS = 16 };

static int need_clip(const g3d_scene *scene, const char *name)
{
    int clip = g3d_scene_find_clip(scene, name);
    if (clip >= 0)
        return clip;
    char names[400] = "";
    for (int i = 0; i < scene->clip_count && strlen(names) < 300; i++)
        snprintf(names + strlen(names), sizeof names - strlen(names), "%s%s", i ? ", " : "", scene->clips[i].name);
    g3d_fail("there is no clip '%s'; %s%s", name, *names ? "the clips are: " : "make one with 'animate'", names);
    return -1;
}

/* The moments of a clip to draw: one, a list, or 8 spread over all of it. */
static bool read_moments(const g3d_scene *scene, const cJSON *c, int *clip, float *moments, int *count)
{
    const cJSON *time = get(c, "time"), *item;
    *clip = -1;
    *count = 1;
    if (!get(c, "clip"))
        return !time || g3d_fail("'time' needs a 'clip'");
    if (boolean(c, "impostor", false))
        return g3d_fail("the far-away picture does not move; leave out 'clip'");
    *clip = need_clip(scene, string(c, "clip", ""));
    if (*clip < 0)
        return false;
    float length = scene->clips[*clip].length;
    if (!time) {
        *count = 8;
        for (int i = 0; i < 8; i++) /* the end of a loop is its start again */
            moments[i] = length * (float)i / (scene->clips[*clip].loop ? 8.0f : 7.0f);
        return true;
    }
    if (cJSON_IsNumber(time)) {
        moments[0] = (float)time->valuedouble;
        return true;
    }
    *count = cJSON_GetArraySize(time);
    if (!cJSON_IsArray(time) || !*count || *count > MAX_MOMENTS)
        return g3d_fail("'time' must be a number of seconds, or a list of up to %d", MAX_MOMENTS);
    int i = 0;
    cJSON_ArrayForEach(item, time)
    {
        if (!cJSON_IsNumber(item))
            return g3d_fail("'time' must list numbers of seconds");
        moments[i++] = (float)item->valuedouble;
    }
    return true;
}

#define VIEWS "iso|iso_back|front|back|left|right|top|bottom"

static bool run_render(g3d_session *session, const cJSON *c, cJSON *result)
{
    static const float angles[8][2] = { { 35, 25 }, { 215, 25 }, { 0, 0 }, { 180, 0 }, { -90, 0 }, { 90, 0 }, { 0, 90 }, { 0, -90 } };
    float cameras[8][2] = { { angles[0][0], angles[0][1] } };
    int count = 1, size = integer(c, "size", 512);
    const cJSON *views = get(c, "view"), *item;
    if (cJSON_IsString(views)) {
        int view = choice(VIEWS, views->valuestring);
        if (view < 0)
            return g3d_fail("there is no view '%s'; use one of: " VIEWS, views->valuestring);
        memcpy(cameras[0], angles[view], sizeof cameras[0]);
    } else if (views) {
        count = 0;
        cJSON_ArrayForEach(item, views)
        {
            int view = cJSON_IsString(item) ? choice(VIEWS, item->valuestring) : -1;
            if (view < 0 || count == 8)
                return g3d_fail("'view' takes up to 8 of: " VIEWS);
            memcpy(cameras[count++], angles[view], sizeof cameras[0]);
        }
        if (!count)
            return g3d_fail("'view' is an empty list");
    }
    if (get(c, "azimuth") || get(c, "elevation")) {
        count = 1;
        cameras[0][0] = number(c, "azimuth", 0);
        cameras[0][1] = number(c, "elevation", 0);
    }
    /* Several moments are drawn as a row for each view. */
    float moments[MAX_MOMENTS] = { 0 };
    int clip, moment_count;
    if (!read_moments(&session->scene, c, &clip, moments, &moment_count))
        return false;
    int tiles = count * moment_count, columns = tiles == 1 ? 1 : tiles <= 4 ? 2 : tiles <= 6 ? 3 : 4;
    if (count > 1 && moment_count > 1)
        columns = moment_count;
    int rows = (tiles + columns - 1) / columns;
    if (size * columns > 4096 || size * rows > 8192)
        return g3d_fail("the image would be %d x %d pixels; use a smaller 'size'", size * columns, size * rows);

    char *path = NULL;
    bool *use;
    if (get(c, "file") && !resolve_path(session, string(c, "file", ""), &path))
        return false;
    if (!find_objects(session, get(c, "object"), &use)) {
        free(path);
        return false;
    }
    int level = integer(c, "lod", 0), collision_count = 0;
    g3d_model model;
    if (level) {
        g3d_model nearest = make_model(&session->scene, use, INT32_MAX, result);
        model = make_lod(&session->scene, use, &nearest, level);
        g3d_model_free(&nearest);
    } else {
        model = g3d_model_new(&session->scene, use);
    }
    g3d_mesh *collisions = NULL;
    bool ok = model.part_count || g3d_fail("there is nothing to draw");
    g3d_scene shown = g3d_scene_clone(&session->scene);
    int root = -1;
    ok = ok && find_skeleton(&shown, use, &root);
    ok = ok && (root >= 0 || !(get(c, "pose") || get(c, "clip") || boolean(c, "joints", false)) ||
                g3d_fail("no skeleton moves these objects yet; use 'skeleton' and then 'attach'"));
    g3d_model posed[MAX_MOMENTS];
    g3d_mesh bones[MAX_MOMENTS];
    int posed_count = 0;
    g3d_matrix *joints = g3d_alloc((size_t)shown.joint_count, sizeof *joints);
    for (; ok && root >= 0 && posed_count < moment_count; posed_count++) {
        g3d_pose *pose = g3d_pose_new(&shown);
        if (clip >= 0)
            g3d_clip_sample(&shown.clips[clip], moments[posed_count], pose);
        ok = read_pose(&shown, get(c, "pose"), pose);
        g3d_pose_matrices(&shown, pose, joints);
        free(pose);
        posed[posed_count] = g3d_model_clone(&model);
        bones[posed_count] = g3d_mesh_new();
        g3d_model_pose(&posed[posed_count], joints);
        if (boolean(c, "joints", false))
            g3d_skeleton_outline(&shown, root, joints, &bones[posed_count]);
    }
    free(joints);
    if (ok && boolean(c, "impostor", false)) {
        g3d_model far = make_far(&shown, posed_count ? &posed[0] : &model, "preview", 512);
        g3d_model_free(&model);
        model = far;
        for (int i = 0; i < posed_count; i++) {
            g3d_model_free(&posed[i]);
            g3d_mesh_free(&bones[i]);
        }
        posed_count = 0;
    }
    ok = ok && make_collisions(&session->scene, use, boolean(c, "collision", false), true, &collisions, &collision_count,
                               result);
    if (ok) {
        g3d_view view = { .size = size, .zoom = number(c, "zoom", 1) };
        view.mode = (g3d_render_mode)choice("shaded|wireframe|uv|normals|density|weights", string(c, "mode", "shaded"));
        view.overlay = collision_count ? &collisions[0] : NULL;
        g3d_view_fit(&view, posed_count ? posed : &model, posed_count ? posed_count : 1);
        view.center = vector(c, "target", view.center);
        int stride = size * columns * 3;
        uint8_t *image = g3d_alloc((size_t)stride * (size_t)(size * rows), 1);
        for (int i = 0; i < tiles; i++) {
            int moment = i % moment_count;
            view.azimuth = cameras[i / moment_count][0];
            view.elevation = cameras[i / moment_count][1];
            view.bones = posed_count && bones[moment].face_count ? &bones[moment] : NULL;
            g3d_render(posed_count ? &posed[moment] : &model, &shown, &view,
                       image + (size_t)(i / columns * size) * (size_t)stride + (size_t)(i % columns * size * 3), stride);
        }
        G3D_RESERVE(session->previews, session->preview_capacity, session->preview_count + 1);
        g3d_preview *preview = &session->previews[session->preview_count];
        ok = g3d_png_encode(image, size * columns, size * rows, 3, &preview->png, &preview->size);
        session->preview_count += ok;
        free(image);
        ok = ok && (!path || g3d_write_file(path, preview->png, preview->size));
        if (path)
            cJSON_AddStringToObject(result, "file", string(c, "file", ""));
        cJSON_AddNumberToObject(result, "triangles", g3d_model_triangles(&model));
        if (count > 1)
            cJSON_AddItemToObject(result, moment_count > 1 ? "views_top_to_bottom" : "views_left_to_right", cJSON_Duplicate(views, true));
        if (moment_count > 1) {
            cJSON *list = cJSON_AddArrayToObject(result, "seconds_left_to_right");
            for (int i = 0; i < moment_count; i++)
                add_rounded(list, moments[i]);
        }
    }
    for (int i = 0; i < collision_count; i++)
        g3d_mesh_free(&collisions[i]);
    free(collisions);
    g3d_model_free(&model);
    g3d_scene_free(&shown);
    for (int i = 0; i < posed_count; i++) {
        g3d_model_free(&posed[i]);
        g3d_mesh_free(&bones[i]);
    }
    free(use);
    free(path);
    return ok;
}

/* ---- Files ---- */

static void move_pivot(g3d_scene *scene, g3d_model *models, int count, g3d_mesh *collisions, int collision_count, int pivot)
{
    g3d_bounds b = g3d_model_bounds(&models[0]);
    g3d_vec3 origin = g3d_mul(g3d_add(b.min, b.max), 0.5f);
    if (pivot == 1)
        origin.y = b.min.y;
    for (int i = 0; i < count; i++)
        for (int p = 0; p < models[i].part_count; p++)
            for (int v = 0; v < models[i].parts[p].vertex_count; v++) {
                g3d_vec3 *position = &models[i].parts[p].vertices[v].position;
                *position = g3d_sub(*position, origin);
            }
    for (int i = 0; i < collision_count; i++)
        for (int v = 0; v < collisions[i].vert_count; v++)
            collisions[i].verts[v] = g3d_sub(collisions[i].verts[v], origin);
    for (int j = 0; j < scene->joint_count; j++)
        scene->joints[j].at = g3d_sub(scene->joints[j].at, origin);
}

/* The share of the asset's picture that a distance version changes clearly,
   drawn about as small as it will be seen. */
static float lod_difference(const g3d_scene *scene, const g3d_model *nearest, const g3d_model *lod)
{
    enum { SIDE = 128 };
    static const float cameras[4][2] = { { 30, 15 }, { 120, 15 }, { 210, 15 }, { 300, 15 } };
    const g3d_model empty = { NULL, 0 };
    uint8_t *images = g3d_alloc(3 * SIDE * SIDE, 3);
    uint8_t *near = images, *far = images + 3 * SIDE * SIDE, *back = far + 3 * SIDE * SIDE;
    g3d_view view = { .size = SIDE, .zoom = 1 };
    g3d_view_fit(&view, nearest, 1);
    int covered = 0, changed = 0;
    for (int i = 0; i < 4; i++) {
        view.azimuth = cameras[i][0];
        view.elevation = cameras[i][1];
        g3d_render(nearest, scene, &view, near, 3 * SIDE);
        g3d_render(lod, scene, &view, far, 3 * SIDE);
        g3d_render(&empty, scene, &view, back, 3 * SIDE);
        for (int p = 0; p < SIDE * SIDE; p++) {
            int apart = 0, solid = 0;
            for (int k = 0; k < 3; k++) {
                int a = near[3 * p + k], b = far[3 * p + k], c = back[3 * p + k];
                apart = abs(a - b) > apart ? abs(a - b) : apart;
                solid |= a != c || b != c;
            }
            covered += solid;
            changed += solid && apart > 45;
        }
    }
    free(images);
    return covered ? (float)changed / (float)covered : 0;
}

static bool run_export(g3d_session *session, const cJSON *c, cJSON *result)
{
    const char *file = string(c, "file", ""), *textures = string(c, "textures", NULL);
    size_t length = strlen(file);
    if (length < 5 || strcmp(file + length - 4, ".glb"))
        return g3d_fail("'file' must end in .glb");
    if (textures && (!g3d_path_is_inside(textures) || !*textures || strlen(textures) > 200 ||
                     strspn(textures, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-/") != strlen(textures)))
        return g3d_fail("'textures' must be a folder name beside the file, using letters, digits, '-', '_' and '/'");
    enum { ONE_FILE, GODOT, SEPARATE };
    int layout = choice("one_file|godot|separate", string(c, "layout", "one_file"));
    int compress = choice("none|meshes|textures|all", string(c, "compress", "none"));
    if (layout == GODOT && (compress & 1))
        return g3d_fail("Godot cannot read compressed meshes; use compress textures with layout godot");
    char *path;
    bool *use;
    if (!resolve_path(session, file, &path))
        return false;
    if (!find_objects(session, get(c, "object"), &use)) {
        free(path);
        return false;
    }
    int far_size = integer(c, "impostor_size", 512);
    if (!power_of_two(far_size)) {
        free(use);
        free(path);
        return false;
    }
    /* A copy, because the far-away picture adds images that are only for the file. */
    g3d_scene copy = g3d_scene_clone(&session->scene), *scene = &copy;
    char name[G3D_NAME_MAX];
    const char *slash = strrchr(file, '/'), *back = strrchr(file, '\\');
    slash = back > slash ? back : slash;
    snprintf(name, sizeof name, "%.*s", G3D_NAME_MAX - 1, slash ? slash + 1 : file);
    if (strrchr(name, '.'))
        *strrchr(name, '.') = 0;

    bool versions = layout != GODOT;
    if (!versions && (get(c, "lods") || boolean(c, "impostor", false)))
        put_warning(result, "layout godot has only the nearest version; use layout separate to get the others");
    g3d_model models[G3D_MAX_LODS + 2];
    int model_count = 1, collision_count = 0;
    models[0] = make_model(scene, use, integer(c, "max_triangles", 5000), result);
    cJSON *warnings = cJSON_CreateArray();
    bool ok = models[0].part_count || g3d_fail("there is nothing to export");
    bool leaves = false;
    for (int i = 0; i < scene->object_count; i++)
        leaves = leaves || (use[i] && g3d_mesh_has_cards(&scene->objects[i].mesh));
    for (int level = 1; ok && versions && level <= integer(c, "lods", 2); level++) {
        g3d_model lod = make_lod(scene, use, &models[0], level);
        int before = g3d_model_triangles(&models[model_count - 1]), after = g3d_model_triangles(&lod);
        if (!after || after > before * 0.85f) {
            put_warning(result, "no LOD %d: the shape cannot lose more triangles without looking different", level);
            g3d_model_free(&lod);
            break;
        }
        /* Leaves are thinned out on purpose, so they always differ. */
        float change = leaves ? 0 : lod_difference(scene, &models[0], &lod);
        if (change > 0.17f)
            put_warning(result, "LOD %d looks different in %.0f%% of the picture, so parts may be missing or poke through; see it "
                                "with render and lod %d, and use fewer 'lods' if it is broken", level, 100 * change, level);
        models[model_count++] = lod;
    }
    bool impostor = ok && versions && boolean(c, "impostor", false);
    if (impostor) {
        models[model_count] = make_far(scene, &models[0], string(c, "name", name), far_size);
        model_count++;
    }
    g3d_mesh *collisions = NULL;
    bool *solid = NULL;
    ok = ok && (!get(c, "collision_from") || find_objects(session, get(c, "collision_from"), &solid));
    ok = ok && make_collisions(scene, solid ? solid : use, choice("none|hull|box|per_object", string(c, "collision", "hull")),
                               !get(c, "collision"), &collisions, &collision_count, result);
    free(solid);
    int pivot = choice("keep|base|center", string(c, "pivot", "keep"));
    if (ok && pivot)
        move_pivot(scene, models, model_count, collisions, collision_count, pivot);

    int root = -1;
    ok = ok && find_skeleton(scene, use, &root);
    if (ok && root >= 0) {
        int joints = 0;
        for (int j = 0; j < scene->joint_count; j++)
            joints += g3d_joint_is_under(scene, j, root);
        cJSON_AddNumberToObject(result, "joints", joints);
        if (joints > 64)
            put_warning(result, "%d joints are slow on phones; stay below 64", joints);
        for (int o = 0; o < scene->object_count; o++)
            if (use[o] && scene->objects[o].root < 0)
                put_warning(result, "'%s' is not attached to the skeleton, so it only follows '%s'", scene->objects[o].name,
                            scene->joints[root].name);
    }

    bool *clips = g3d_alloc((size_t)scene->clip_count + 1, sizeof *clips);
    const cJSON *wanted = get(c, "clips"), *one = cJSON_IsArray(wanted) ? wanted->child : wanted;
    for (int i = 0; i < scene->clip_count; i++)
        clips[i] = !wanted;
    for (; ok && one; one = cJSON_IsArray(wanted) ? one->next : NULL) {
        int clip = need_clip(scene, one->valuestring);
        ok = clip >= 0;
        if (ok)
            clips[clip] = true;
    }
    if (ok && scene->clip_count && root < 0)
        put_warning(result, "no clips were written, because these objects are not attached to a skeleton");

    if (ok) {
        g3d_export options = { .path = path, .name = string(c, "name", name), .textures = textures,
                               .max_texture = integer(c, "max_texture", 1024), .models = models,
                               .model_count = model_count, .collisions = collisions, .collision_count = collision_count,
                               .root = root, .pack_meshes = (compress & 1) != 0,
                               .pack_textures = (compress & 2) != 0, .clips = clips, .godot = layout == GODOT };
        cJSON_AddStringToObject(result, "file", file);
        cJSON *lods = cJSON_AddArrayToObject(result, "lods");
        for (int i = 0; i < model_count; i++) {
            cJSON *entry = cJSON_CreateObject();
            cJSON_AddNumberToObject(entry, "triangles", g3d_model_triangles(&models[i]));
            cJSON_AddNumberToObject(entry, "vertices", g3d_model_vertices(&models[i]));
            if (impostor && i == model_count - 1)
                cJSON_AddBoolToObject(entry, "impostor", true);
            cJSON_AddItemToArray(lods, entry);
        }
        g3d_bounds bounds = g3d_model_bounds(&models[0]);
        put_vector(result, "size_m", g3d_sub(bounds.max, bounds.min));
        cJSON_AddNumberToObject(result, "materials", models[0].part_count);
        cJSON_AddNumberToObject(result, "collision_shapes", collision_count);
        int plants = 0;
        for (int p = 0; p < models[0].part_count; p++)
            plants += models[0].parts[p].material >= 0 && scene->materials[models[0].parts[p].material].plants[0];
        if (models[0].part_count > 2)
            put_warning(result, "%d materials means %d draw calls; a trim sheet would need one%s", models[0].part_count,
                        models[0].part_count, plants > 1 ? ", and 'with' in 'cutout' puts two plants in one image" : "");
        for (int p = 0; p < models[0].part_count; p++) {
            if (models[0].parts[p].material < 0)
                put_warning(result, "some faces have no material");
            if (models[0].parts[p].vertex_count > 65535)
                put_warning(result, "a part has more than 65,535 vertices, which some phones draw slowly");
        }
        put_empty(scene, &models[0], result);
        if (layout != ONE_FILE)
            options.model_count = 1;
        if (layout == SEPARATE)
            options.collision_count = 0;
        ok = g3d_gltf_write(scene, &options, result, warnings);
        if (ok && compress) {
            /* The same file in the plain form, to compare with. */
            g3d_export plain = options;
            plain.path = NULL;
            plain.pack_meshes = plain.pack_textures = false;
            cJSON *measured = cJSON_CreateObject(), *before = cJSON_AddObjectToObject(result, "without_compression"), *ignored = cJSON_CreateArray();
            ok = g3d_gltf_write(scene, &plain, measured, ignored);
            static const char *const keys[] = { "file_bytes", "texture_bytes" };
            for (int i = 0; i < 2; i++)
                cJSON_AddItemToObject(before, keys[i], cJSON_DetachItemFromObject(measured, keys[i]));
            cJSON_Delete(measured);
            cJSON_Delete(ignored);
        }
        cJSON *others = layout == SEPARATE ? cJSON_AddArrayToObject(result, "other_files") : NULL;
        for (int i = 1; others && ok && i <= model_count; i++) {
            /* The versions, and then the collision. */
            bool last = i == model_count;
            if (last && !collision_count)
                break;
            char ending[24], part[G3D_NAME_MAX + 24], *other = g3d_alloc(strlen(path) + 24, 1);
            snprintf(ending, sizeof ending, last ? "_collision" : "_LOD%d", i);
            snprintf(part, sizeof part, "%.60s%s", options.name, last ? "" : ending);
            sprintf(other, "%.*s%s.glb", (int)strlen(path) - 4, path, ending);
            g3d_export extra = options;
            extra.path = other;
            extra.clips = NULL;
            extra.name = part;
            extra.models = &models[i % model_count];
            extra.model_count = !last;
            extra.collision_count = last ? collision_count : 0;
            cJSON *entry = cJSON_CreateObject();
            char *shown = g3d_alloc(length + 24, 1);
            sprintf(shown, "%.*s%s.glb", (int)length - 4, file, ending);
            cJSON_AddStringToObject(entry, "file", shown);
            free(shown);
            cJSON *report = cJSON_CreateObject();
            ok = g3d_gltf_write(scene, &extra, report, warnings);
            cJSON_AddItemToObject(entry, "file_bytes", cJSON_DetachItemFromObject(report, "file_bytes"));
            cJSON_AddItemToArray(others, entry);
            cJSON_Delete(report);
            free(other);
        }
        cJSON *item;
        cJSON_ArrayForEach(item, warnings) put_warning(result, "%s", item->valuestring);
    }
    cJSON_Delete(warnings);
    free(clips);
    for (int i = 0; i < model_count; i++)
        g3d_model_free(&models[i]);
    g3d_scene_free(&copy);
    for (int i = 0; i < collision_count; i++)
        g3d_mesh_free(&collisions[i]);
    free(collisions);
    free(use);
    free(path);
    return ok;
}

static bool run_import(g3d_session *session, const cJSON *c, cJSON *result)
{
    char *path;
    if (!resolve_path(session, string(c, "file", ""), &path))
        return false;
    cJSON *objects = cJSON_CreateArray(), *warnings = cJSON_CreateArray(), *item, *entries;
    int clips = session->scene.clip_count;
    bool ok = g3d_gltf_read(&session->scene, path, session->confined, objects, warnings);
    if (ok) {
        entries = cJSON_AddArrayToObject(result, "objects");
        cJSON_ArrayForEach(item, objects)
        {
            cJSON *entry = cJSON_CreateObject();
            put_object(entry, &session->scene.objects[g3d_scene_find_object(&session->scene, item->valuestring)]);
            cJSON_AddItemToArray(entries, entry);
        }
        if (session->scene.clip_count > clips) {
            entries = cJSON_AddArrayToObject(result, "clips");
            for (int i = clips; i < session->scene.clip_count; i++)
                cJSON_AddItemToArray(entries, cJSON_CreateString(session->scene.clips[i].name));
        }
        cJSON_ArrayForEach(item, warnings) put_warning(result, "%s", item->valuestring);
    }
    cJSON_Delete(objects);
    cJSON_Delete(warnings);
    free(path);
    return ok;
}

static bool run_save_script(g3d_session *session, const cJSON *c, cJSON *result)
{
    char *path;
    if (!resolve_path(session, string(c, "file", ""), &path))
        return false;
    char *text = cJSON_Print(session->log);
    bool ok = g3d_write_file(path, text, strlen(text));
    cJSON_free(text);
    free(path);
    cJSON_AddStringToObject(result, "file", string(c, "file", ""));
    cJSON_AddNumberToObject(result, "commands", cJSON_GetArraySize(session->log));
    return ok;
}

static void set_log_size(cJSON *log, int size)
{
    while (cJSON_GetArraySize(log) > size)
        cJSON_DeleteItemFromArray(log, cJSON_GetArraySize(log) - 1);
}

static bool run_undo(g3d_session *session, const cJSON *c, cJSON *result)
{
    (void)c;
    if (!session->history_count)
        return g3d_fail("there is nothing to undo");
    g3d_snapshot *last = &session->history[--session->history_count];
    g3d_scene_free(&session->scene);
    session->scene = last->scene;
    set_log_size(session->log, last->log_size);
    cJSON_AddNumberToObject(result, "objects", session->scene.object_count);
    return true;
}

static bool run_clear(g3d_session *session, const cJSON *c, cJSON *result)
{
    (void)c;
    (void)result;
    g3d_scene_free(&session->scene);
    set_log_size(session->log, 0);
    return true;
}

/* ---- The command table ---- */

typedef enum { NUMBER, INTEGER, BOOLEAN, STRING, CHOICE, COLOR, VECTOR, NAMES, ANY } parameter_type;

typedef struct {
    const char *name;
    parameter_type type;
    bool required;
    double min, max;
    const char *choices, *help;
} parameter;

enum { CHANGES_SCENE = 1, ALONE = 2 };

typedef struct {
    const char *name;
    bool (*run)(g3d_session *, const cJSON *, cJSON *);
    int flags;
    const char *help;
    const parameter *parameters;
} command;

#define P static const parameter
#define END { 0 }
#define OBJECT { "object", STRING, true, 0, 0, NULL, "Name of the object." }
#define OBJECTS { "object", NAMES, false, 0, 0, NULL, "A name or a list of names. Default: all objects." }
#define SELECT { "select", ANY, false, 0, 0, NULL, SELECT_HELP " Default: all." }
#define SELECT_REQUIRED { "select", ANY, true, 0, 0, NULL, SELECT_HELP }
#define AXIS(text) { "axis", CHOICE, false, 0, 0, "x|y|z", text }
#define SURFACE_PARAMETERS \
    { "pattern", CHOICE, true, 0, 0, PATTERNS, "rough suits stone, plaster, rust and soil. planks has rows of boards with dark joints and their ends; wood is the same grain without joints, for single beams and slats. Both run along U, bark along V. metal is lightly scratched." }, \
    { "patches", NUMBER, false, 0, 1, NULL, "Share of the surface covered by rust, moss or bare spots. 0.2 is weathered, 0.6 is neglected. Default 0." }, \
    { "patch_color", COLOR, false, 0, 0, NULL, "Default rust; try #4d5a2b for moss." }, \
    { "color", COLOR, false, 0, 0, NULL, "Main color, like #a8743f." }, \
    { "color2", COLOR, false, 0, 0, NULL, "Color of joints, dirt and grain." }, \
    { "roughness", NUMBER, false, 0, 1, NULL, "0 is a mirror, 1 is chalk. Default 0.75, metal 0.45." }, \
    { "metallic", NUMBER, false, 0, 1, NULL, "0 or 1. Default 0, metal 1." }, \
    { "bump", NUMBER, false, 0, 2, NULL, "Depth of the relief. Default 0.5." }, \
    { "repeat", INTEGER, false, 1, 64, NULL, "Rows of boards or bricks, or size of the detail: more is finer." }, \
    { "seed", INTEGER, false, 0, 1000000, NULL, "Changes the random detail." }

P add_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "A new name." },
    { "shape", CHOICE, true, 0, 0, SHAPES, "lathe spins 'points' around Y. tube follows 'points'. prism gives 'depth' to an outline. mesh takes 'points' and 'faces'." },
    { "at", VECTOR, false, 0, 0, NULL, "Where the shape's centre goes; an offset for lathe, tube, prism and mesh. Default [0,0,0]." },
    { "rotate", VECTOR, false, 0, 0, NULL, "Degrees around X, then Y, then Z, before moving to 'at'." },
    { "size", VECTOR, false, 0, 0, NULL, "box and plane: width, height, depth. Default 1. A plane faces up." },
    { "radius", NUMBER, false, 1e-4, 1e4, NULL, "Round shapes. Default 0.5; tube 0.1." },
    { "top", NUMBER, false, 0, 1e4, NULL, "cylinder and cone: radius at the top." },
    { "height", NUMBER, false, 1e-4, 1e4, NULL, "cylinder and cone. Default 1." },
    { "thickness", NUMBER, false, 1e-4, 1e4, NULL, "torus: radius of the ring itself." },
    { "depth", NUMBER, false, 1e-4, 1e4, NULL, "prism: thickness along Z. Default 0.1." },
    { "segments", INTEGER, false, 3, 256, NULL, "Sides around round shapes. Default 16; tube 8. Small props need 8 to 12." },
    { "sides", INTEGER, false, 3, 64, NULL, "torus: sides of the ring. Default 8." },
    { "detail", INTEGER, false, 0, 5, NULL, "icosphere: 0 has 20 triangles, each step has 4 times more. Default 2." },
    { "points", ANY, false, 0, 0, NULL, "lathe: [radius, y] list, bottom to top. prism: [x, y] outline. tube and mesh: [x, y, z] list." },
    { "loop", BOOLEAN, false, 0, 0, NULL, "lathe: join the last point to the first, for hoops and rims. Default false closes the ends with discs." },
    { "radii", ANY, false, 0, 0, NULL, "tube: one radius per point, instead of 'radius'." },
    { "faces", ANY, false, 0, 0, NULL, "mesh: lists of point numbers, counter-clockwise from outside." }, END };
P transform_parameters[] = { OBJECT, SELECT,
    { "move", VECTOR, false, 0, 0, NULL, "Metres." },
    { "rotate", VECTOR, false, 0, 0, NULL, "Degrees around X, then Y, then Z." },
    { "scale", ANY, false, 0, 0, NULL, "A number or [x, y, z]." },
    { "pivot", VECTOR, false, 0, 0, NULL, "Point that stays fixed. Default: centre of what is moved." }, END };
P extrude_parameters[] = { OBJECT, SELECT_REQUIRED,
    { "distance", NUMBER, true, -1e4, 1e4, NULL, "Metres outwards; negative goes inwards." },
    { "direction", VECTOR, false, 0, 0, NULL, "Default: the way the faces point." },
    { "scale", NUMBER, false, 0.001, 100, NULL, "Size of the new end. Default 1." }, END };
P inset_parameters[] = { OBJECT, SELECT_REQUIRED,
    { "amount", NUMBER, true, 1e-5, 1e4, NULL, "Width of the border." },
    { "depth", NUMBER, false, -1e4, 1e4, NULL, "Moves the inner face out, or in when negative, which slopes the border. For straight walls, extrude 'last' afterwards instead." }, END };
P bevel_parameters[] = { OBJECT, SELECT,
    { "amount", NUMBER, true, 1e-5, 1e4, NULL, "How far the cut starts from the edge." },
    { "angle", NUMBER, false, 1, 179, NULL, "Only cuts edges sharper than this. Default 30." }, END };
P subdivide_parameters[] = { OBJECT,
    { "levels", INTEGER, false, 1, 4, NULL, "Each level has 4 times more faces. Default 1." },
    { "smooth", BOOLEAN, false, 0, 0, NULL, "Rounds the shape (Catmull-Clark). Default true." }, END };
P delete_faces_parameters[] = { OBJECT, SELECT_REQUIRED, END };
P mirror_parameters[] = { OBJECT, AXIS("Direction to mirror in. Default x."),
    { "offset", NUMBER, false, -1e4, 1e4, NULL, "Position of the mirror. Default 0." }, END };
P array_parameters[] = { OBJECT,
    { "count", INTEGER, true, 2, 1000, NULL, "Total, with the original." },
    { "move", VECTOR, false, 0, 0, NULL, "Added for each copy." },
    { "rotate", VECTOR, false, 0, 0, NULL, "Added for each copy. For a ring of 6 use [0, 60, 0]." },
    { "pivot", VECTOR, false, 0, 0, NULL, "Centre of the rotation. Default [0,0,0]." }, END };
P deform_parameters[] = { OBJECT,
    { "type", CHOICE, true, 0, 0, "taper|twist|roughen", "" },
    AXIS("taper and twist. Default y."),
    { "factor", NUMBER, false, 0.001, 100, NULL, "taper: size at the far end." },
    { "angle", NUMBER, false, -3600, 3600, NULL, "twist: degrees at the far end." },
    { "amount", NUMBER, false, 0, 1e4, NULL, "roughen: how far the surface moves." },
    { "size", NUMBER, false, 1e-3, 1e4, NULL, "roughen: size of the lumps. Default 0.25." },
    { "seed", INTEGER, false, 0, 1000000, NULL, "roughen. Default 1." }, END };
P shade_parameters[] = { OBJECTS,
    { "angle", NUMBER, true, 0, 180, NULL, "Edges sharper than this look hard. 0 is faceted, 180 is fully smooth." }, END };
P object_parameters[] = { OBJECT, END };
P duplicate_parameters[] = { OBJECT, { "name", STRING, true, 0, 0, NULL, "A new name." },
    { "move", VECTOR, false, 0, 0, NULL, "Metres." }, END };
P join_parameters[] = { OBJECTS, { "name", STRING, false, 0, 0, NULL, "Default: the first object's name." }, END };
P delete_parameters[] = { { "object", NAMES, true, 0, 0, NULL, "A name or a list of names." }, END };
P material_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "New or existing; only the values given are changed." },
    { "color", COLOR, false, 0, 0, NULL, "Like #a8743f. #rrggbbaa is see-through." },
    { "metallic", NUMBER, false, 0, 1, NULL, "0 or 1. Default 0." },
    { "roughness", NUMBER, false, 0, 1, NULL, "0 is a mirror, 1 is chalk. Default 0.8." },
    { "emissive", COLOR, false, 0, 0, NULL, "Glow." },
    { "color_map", STRING, false, 0, 0, NULL, "PNG or JPEG file." },
    { "normal_map", STRING, false, 0, 0, NULL, "Tangent space, green up." },
    { "surface_map", STRING, false, 0, 0, NULL, "Roughness in green, metallic in blue. Set both values to 1 to use it fully." },
    { "occlusion_map", STRING, false, 0, 0, NULL, "Red channel." },
    { "emissive_map", STRING, false, 0, 0, NULL, "" },
    { "alpha", CHOICE, false, 0, 0, "opaque|cutout|blend", "Prefer cutout for leaves; blend is slow on phones." },
    { "double_sided", BOOLEAN, false, 0, 0, NULL, "" }, END };
P surface_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "Name of the material." }, SURFACE_PARAMETERS,
    { "size", INTEGER, false, 64, 2048, NULL, "Pixels; a power of two. Default 512." }, END };
P trim_sheet_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "Name of the material." },
    { "strips", ANY, true, 0, 0, NULL, "List of 2 to 16 objects, top to bottom. Each has name, height (share of the sheet) and the parameters of 'surface' except size." },
    { "size", INTEGER, false, 64, 2048, NULL, "Pixels; a power of two. Default 1024." },
    { "covers", NUMBER, false, 0.01, 100, NULL, "Metres of surface the whole sheet stands for at its finest. Faces lower than their strip show part of it. Default 1." }, END };
P joint_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "" },
    { "parent", STRING, false, 0, 0, NULL, "" },
    { "at", VECTOR, true, 0, 0, NULL, "" },
    { "tail", VECTOR, false, 0, 0, NULL, "" },
    { "mirror", BOOLEAN, false, 0, 0, NULL, "" },
    { "bone", BOOLEAN, false, 0, 0, NULL, "" }, END };
P skeleton_parameters[] = {
    { "joints", ANY, true, 0, 0, NULL, "List of objects, parents first. Each has name, at ([x, y, z] in the rest pose, inside the shape) and parent (a joint's name; leave it out only for the first). Optional: tail ([x, y, z], where the last bone of a chain ends, such as the fingertips), mirror (true also makes the other side: name it with _l or _r at the end), bone (false moves no surface by itself, for a root on the ground). A name that exists moves that joint." }, END };
P attach_parameters[] = { OBJECTS,
    { "root", STRING, false, 0, 0, NULL, "First joint of the skeleton. Needed only when there are several." },
    { "softness", NUMBER, false, 0.05, 1, NULL, "How wide it bends around joints. Default 0.5; 0.1 suits robots and armour." },
    { "weights", ANY, false, 0, 0, NULL, "Set by hand: a joint, for parts that do not bend such as a helmet, or up to 4 like {\"neck\": 0.3, \"head\": 0.7}. Default: worked out from the distance to the bones." },
    { "select", ANY, false, 0, 0, NULL, SELECT_HELP " Only these faces get 'weights', or go back to automatic without it. Default: all." }, END };
P key_parameters[] = {
    { "time", NUMBER, true, 0, G3D_CLIP_SECONDS, NULL, "" },
    { "pose", ANY, false, 0, 0, NULL, "" },
    { "move", ANY, false, 0, 0, NULL, "" },
    { "scale", ANY, false, 0, 0, NULL, "" }, END };
P animate_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "Name of the clip, for the game. An existing clip is replaced." },
    { "motion", CHOICE, false, 0, 0, MOTIONS, "Ready-made. idle, walk and run suit a body with two legs that faces +Z, and move on the spot: the result says how fast the game should move it. bob floats up and down, spin turns on the spot. open and close turn one joint, such as a lid." },
    { "keys", ANY, false, 0, 0, NULL, "Your own: a list like {\"time\": 0.5, \"pose\": {\"arm_l\": [0, 0, -40]}, \"move\": {\"hips\": [0, -0.05, 0]}, \"scale\": {\"head\": 1.1}}. time is in seconds. pose is in degrees as in 'render', and may pass 180. move is in metres from the rest pose. Name in each key only the joints that have one there. With 'motion', these joints follow the keys instead." },
    { "length", NUMBER, false, 0.05, G3D_CLIP_SECONDS, NULL, "Seconds. Default: the time of the last key, or what suits the motion; longer legs step more slowly." },
    { "loop", BOOLEAN, false, 0, 0, NULL, "Repeats: the last key blends into the first. Default true for idle, walk, run, bob and spin." },
    { "blend", CHOICE, false, 0, 0, "smooth|linear", "How keys run into each other. Default smooth." },
    { "stride", NUMBER, false, 1e-3, 1e3, NULL, "walk, run: metres covered in one cycle of two steps. Default from the length of the legs." },
    { "joints", ANY, false, 0, 0, NULL, "idle, walk, run: which joints are which, if their names are unusual: {\"leg_l\": \"your joint\"}. Known are hips, spine, chest, neck, head, and arm, elbow, hand, leg, knee, foot with _l or _r." },
    { "joint", STRING, false, 0, 0, NULL, "bob, spin, open, close: the joint that moves. Default the first." },
    AXIS("bob, spin, open, close: Default y, or x for open and close."),
    { "angle", NUMBER, false, -36000, 36000, NULL, "open, close: degrees from the rest pose, which is shut; default 90. A lid hinged at the back opens with a negative angle around x. spin: default 360." },
    { "amount", NUMBER, false, 0, 1e3, NULL, "bob: metres up and down. Default 5% of the size." },
    { "root", STRING, false, 0, 0, NULL, "First joint of the skeleton. Needed only when there are several." }, END };
P strip_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "" },
    { "height", NUMBER, false, 0.01, 100, NULL, "" }, SURFACE_PARAMETERS, END };
P assign_parameters[] = { OBJECTS, SELECT,
    { "material", STRING, true, 0, 0, NULL, "Name of the material." },
    { "strip", STRING, false, 0, 0, NULL, "Trim sheets: fits each face's height to this strip, repeating along its length. Neighbouring faces continue it." },
    { "along", CHOICE, false, 0, 0, "x|y|z|around", "Trim sheets: the way the strip runs. around is level, in a ring about the object's upright middle: for bricks on round walls and wells. Default: each face's longest edge, which is upright on many round shapes." }, END };
P boolean_parameters[] = {
    { "object", STRING, true, 0, 0, NULL, "The object that is changed. It must be closed." },
    { "type", CHOICE, true, 0, 0, "subtract|union|intersect", "subtract cuts the others out. union joins them and removes what is hidden inside. intersect keeps only what they share." },
    { "with", NAMES, false, 0, 0, NULL, "The other objects, which are used up. For union you can leave it out, to join the object's own overlapping pieces." },
    { "keep", BOOLEAN, false, 0, 0, NULL, "Leave the other objects in the scene. Default false." }, END };
P cutout_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "Name of the material." },
    { "pattern", CHOICE, true, 0, 0, CUTOUTS, "leaves, needles and grass hold 4 different twigs or tufts for 'scatter'. The rest are for 'decal': stain runs down from the top, stripes and arrow are worn paint." },
    { "with", CHOICE, false, 0, 0, PLANTS, "A second kind of plant in the same image, which saves a draw call. Pick one with 'plant' in 'scatter'." },
    { "with_color", COLOR, false, 0, 0, NULL, "Main color of the second plant." },
    { "with_color2", COLOR, false, 0, 0, NULL, "Mixed in from leaf to leaf." },
    { "color", COLOR, false, 0, 0, NULL, "Main color." },
    { "color2", COLOR, false, 0, 0, NULL, "Mixed in from leaf to leaf, or the other stripes." },
    { "roughness", NUMBER, false, 0, 1, NULL, "Default 0.75 for plants, else 0.85." },
    { "wear", NUMBER, false, 0, 1, NULL, "stripes and arrow: how much paint has come off. Default 0.4." },
    { "size", INTEGER, false, 64, 2048, NULL, "Pixels; a power of two. Default 512 for plants, else 256." },
    { "seed", INTEGER, false, 0, 1000000, NULL, "Changes the drawing." }, END };
P scatter_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "Name of the new object that holds the cards." },
    { "object", STRING, true, 0, 0, NULL, "The shape they go on." }, SELECT,
    { "material", STRING, true, 0, 0, NULL, "From 'cutout', or any with a see-through color image." },
    { "place", CHOICE, false, 0, 0, "crown|stand|lie|branch", "crown fills the shape with leaves and then removes it: use a rough ball. stand is for grass, upright on the surface. lie is for ivy and fallen leaves, flat against it. branch is for pines: twigs reach from the upright middle to the shape, drooping, and the shape is removed: use one tall cone a little wider than the tree, needles, and about 250 cards. Default crown." },
    { "count", INTEGER, true, 1, 5000, NULL, "Number of cards; each costs 4 to 8 triangles, or half that with lie. 40 to 90 make a tree for a phone." },
    { "size", NUMBER, true, 1e-3, 1e3, NULL, "Metres across a whole twig or tuft. Large cards look fuller for less: about 0.6 times the crown's width." },
    { "vary", NUMBER, false, 0, 0.9, NULL, "How much sizes differ. Default 0.3." },
    { "plant", CHOICE, false, 0, 0, PLANTS, "Which plant to use of a 'cutout' made with 'with'. Default: both mixed." },
    { "cells", INTEGER, false, 1, 8, NULL, "Drawings along each side of the image. Known for 'cutout'; else 1." },
    { "keep", BOOLEAN, false, 0, 0, NULL, "Keep the shape. Default true, but false for crown and branch." },
    { "seed", INTEGER, false, 0, 1000000, NULL, "Changes the arrangement." }, END };
P decal_parameters[] = {
    { "name", STRING, true, 0, 0, NULL, "Name of the new object." },
    { "object", STRING, true, 0, 0, NULL, "The object it is laid on. Do this after shaping it: the decal does not follow later edits." },
    { "material", STRING, true, 0, 0, NULL, "From 'cutout', or any other." },
    { "strip", STRING, false, 0, 0, NULL, "Use this strip of a trim sheet, which saves a draw call." },
    { "at", VECTOR, true, 0, 0, NULL, "Its centre, on or near the surface." },
    { "size", ANY, true, 0, 0, NULL, "[width, height] in metres." },
    { "rotate", NUMBER, false, -360, 360, NULL, "Degrees counter-clockwise, seen from the front." },
    { "direction", VECTOR, false, 0, 0, NULL, "The way it faces. Default: like the nearest face." },
    { "depth", NUMBER, false, 1e-4, 1e4, NULL, "How far the surface may lie in front of or behind 'at'. Default half the size." },
    { "offset", NUMBER, false, 1e-5, 1, NULL, "Height above the surface, so that they do not flicker. Default 0.003 metres." }, END };
P shadow_parameters[] = {
    { "strength", NUMBER, false, 0, 1, NULL, "0 turns them off. Default 0.7." },
    { "reach", NUMBER, false, 1e-3, 100, NULL, "How far apart surfaces can be and still darken each other, in metres. Default 0.3." }, END };
P bake_parameters[] = {
    { "object", STRING, true, 0, 0, NULL, "The object that gets the textures. Join its pieces first." },
    { "name", STRING, true, 0, 0, NULL, "Name of the new material. It replaces every material of the object." },
    { "from", NAMES, false, 0, 0, NULL, "Detailed objects in the same place, whose shape and materials are copied. Default: the object itself, which combines its materials into one." },
    { "size", INTEGER, false, 64, 2048, NULL, "Pixels; a power of two. Default 1024." },
    { "distance", NUMBER, false, 1e-5, 100, NULL, "How far the detailed surface may lie from the object, in metres. Default 3% of its size." },
    { "shadow", NUMBER, false, 0, 1, NULL, "Strength of soft shadows in corners. Default 0.8." },
    { "reach", NUMBER, false, 1e-4, 100, NULL, "Reach of soft shadows and dirt, in metres. Default 20% of the size." },
    { "wear", NUMBER, false, 0, 1, NULL, "Rubs outer edges down to wear_color. 0.3 is used, 0.8 is battered. Default 0." },
    { "edge", NUMBER, false, 1e-5, 100, NULL, "Width of the worn edges, in metres. Keep it below the thickness of thin pieces. Default 1.2% of the size." },
    { "wear_color", COLOR, false, 0, 0, NULL, "Bare material under paint or varnish. Default: a paler or shinier version of each material." },
    { "wear_metallic", NUMBER, false, 0, 1, NULL, "With wear_color. 1 for painted metal. Default 0." },
    { "wear_roughness", NUMBER, false, 0, 1, NULL, "With wear_color. Default 0.6." },
    { "dirt", NUMBER, false, 0, 1, NULL, "Collects dirt in corners. Default 0." },
    { "dirt_color", COLOR, false, 0, 0, NULL, "" },
    { "samples", INTEGER, false, 4, 256, NULL, "Rays per pixel. Fewer is faster and grainier. Default 32." },
    { "seed", INTEGER, false, 0, 1000000, NULL, "Changes the pattern of wear and dirt." }, END };
P uv_parameters[] = { OBJECT,
    { "method", CHOICE, true, 0, 0, "smart|box|planar|cylinder", "smart never overlaps and is the default for new objects. box tiles and suits 'surface' materials. cylinder wraps around Y." },
    { "scale", NUMBER, false, 1e-3, 1e4, NULL, "box: metres covered by one tile. Default 1." },
    AXIS("planar: direction to project along. Default y."), END };
P inspect_parameters[] = { OBJECTS,
    { "faces", BOOLEAN, false, 0, 0, NULL, "Also list faces with id, center, normal and area." }, END };
P render_parameters[] = {
    { "file", STRING, false, 0, 0, NULL, "PNG to save. Not needed over MCP, which returns the image." },
    { "view", ANY, false, 0, 0, NULL, "A name or a list for several in one image: " VIEWS ". Default iso." },
    { "azimuth", NUMBER, false, -360, 360, NULL, "Own camera angle, instead of 'view'. 0 is the front, 90 the right." },
    { "elevation", NUMBER, false, -90, 90, NULL, "Own camera height angle." },
    { "zoom", NUMBER, false, 0.1, 20, NULL, "Default 1 fits everything." },
    { "target", VECTOR, false, 0, 0, NULL, "Point in the middle of the image, to zoom in on a detail. Default: the middle of everything." },
    { "size", INTEGER, false, 64, 2048, NULL, "Pixels per view. Default 512." },
    { "mode", CHOICE, false, 0, 0, "shaded|wireframe|uv|normals|density|weights", "weights colors the surface by the joint that moves it. wireframe shows polygon edges, with selected faces in orange. uv shows a checker: squares should look square and even. density colours texture pixels per metre: blue below 256, green near 512, red above 1024." },
    OBJECTS,
    { "lod", INTEGER, false, 0, G3D_MAX_LODS, NULL, "Draw this distance version. Default 0, the nearest." },
    { "pose", ANY, false, 0, 0, NULL, "Bend it to test a skeleton: {\"elbow_l\": [0, 0, 60], ...}, in degrees around X, then Y, then Z. Children follow." },
    { "clip", STRING, false, 0, 0, NULL, "Draw moments of this clip, in one image. 'pose' then changes some of its joints." },
    { "time", ANY, false, 0, 0, NULL, "Seconds into the clip: a number, or a list of up to 16. Default: 8 spread over the clip." },
    { "joints", BOOLEAN, false, 0, 0, NULL, "Draw the skeleton in orange on top." },
    { "impostor", BOOLEAN, false, 0, 0, NULL, "Draw the flat pictures that stand in for the model far away." },
    { "collision", BOOLEAN, false, 0, 0, NULL, "Outline one hull around the objects in green. To see other shapes, render the objects named in 'collision_from'." }, END };
P export_parameters[] = {
    { "file", STRING, true, 0, 0, NULL, "Ends in .glb." }, OBJECTS,
    { "name", STRING, false, 0, 0, NULL, "Name inside the file. Default: the file name." },
    { "textures", STRING, false, 0, 0, NULL, "Folder beside the file for textures shared between assets. Default: inside the file." },
    { "lods", INTEGER, false, 0, G3D_MAX_LODS, NULL, "Distance versions, each with half the triangles. Default 2." },
    { "layout", CHOICE, false, 0, 0, "one_file|godot|separate", "one_file holds everything, with only the nearest version in its main scene. godot is for Godot 4: the collision becomes a physics body, and Godot makes its own distance versions, so none are written. separate writes them as extra files ending in _LOD1.glb and _collision.glb, for any other engine. Default one_file." },
    { "compress", CHOICE, false, 0, 0, "none|meshes|textures|all", "For games that load files while they run. textures writes KTX2 images, which stay compressed in the memory of a phone. meshes packs the shape to about a third. The engine must know KHR_texture_basisu for the one and EXT_meshopt_compression for the other; Godot 4 reads only textures. Default none." },
    { "clips", NAMES, false, 0, 0, NULL, "Clips to write. Default: all. With layout godot, repeating clips are marked so that Godot loops them." },
    { "impostor", BOOLEAN, false, 0, 0, NULL, "Add a last version of 8 triangles: two crossed pictures of the asset. For trees and buildings that are seen from afar. Default false." },
    { "impostor_size", INTEGER, false, 64, 2048, NULL, "Pixels of its image, which holds 4 sides; a power of two. Default 512." },
    { "collision", CHOICE, false, 0, 0, "none|hull|box|per_object", "Default hull. per_object suits shapes with gaps, like a table." },
    { "collision_from", NAMES, false, 0, 0, NULL, "Objects that the collision follows. They need not be in the export: simple boxes keep a doorway open, and leaving out a door lets it move. Default: the exported objects." },
    { "max_triangles", INTEGER, false, 4, 500000, NULL, "Default 5000. Above it the model is simplified." },
    { "max_texture", INTEGER, false, 16, 4096, NULL, "Pixels. Default 1024. Larger textures are scaled down." },
    { "pivot", CHOICE, false, 0, 0, "keep|base|center", "Where the asset's origin goes. base is the middle of the bottom. Default keep." }, END };
P import_parameters[] = { { "file", STRING, true, 0, 0, NULL, "A .glb or .gltf file." }, END };
P save_script_parameters[] = { { "file", STRING, true, 0, 0, NULL, "A .json file." }, END };
P no_parameters[] = { END };

static const command commands[] = {
    { "add", run_add, CHANGES_SCENE, "Add an object.", add_parameters },
    { "transform", run_transform, CHANGES_SCENE, "Scale, rotate and move an object or some of its faces.", transform_parameters },
    { "extrude", run_extrude, CHANGES_SCENE, "Pull faces out, with walls behind them.", extrude_parameters },
    { "inset", run_inset, CHANGES_SCENE, "Put a smaller face inside each face, for panels and frames.", inset_parameters },
    { "bevel", run_bevel, CHANGES_SCENE, "Cut sharp edges, so that they catch light. Needs a closed shape, so do it before delete_faces.", bevel_parameters },
    { "subdivide", run_subdivide, CHANGES_SCENE, "Split every face in smaller ones.", subdivide_parameters },
    { "delete_faces", run_delete_faces, CHANGES_SCENE, "Remove faces, such as ones that are never seen.", delete_faces_parameters },
    { "mirror", run_mirror, CHANGES_SCENE, "Add a mirrored half, joined where it touches the mirror.", mirror_parameters },
    { "array", run_array, CHANGES_SCENE, "Repeat an object in a row or ring.", array_parameters },
    { "deform", run_deform, CHANGES_SCENE, "Bend the whole shape. Needs enough faces: subdivide first with smooth false.", deform_parameters },
    { "shade", run_shade, CHANGES_SCENE, "Choose which edges look hard. New objects use 30.", shade_parameters },
    { "flip", run_flip, CHANGES_SCENE, "Turn an object's faces the other way.", object_parameters },
    { "duplicate", run_duplicate, CHANGES_SCENE, "Copy an object.", duplicate_parameters },
    { "join", run_join, CHANGES_SCENE, "Combine objects into one. It keeps the 'shade' angle and the 'uv' method of the first.", join_parameters },
    { "delete", run_delete, CHANGES_SCENE, "Remove objects.", delete_parameters },
    { "material", run_material, CHANGES_SCENE, "Make or change a plain material, or one from image files.", material_parameters },
    { "surface", run_surface, CHANGES_SCENE, "Make a tiling material with matching color, normal and roughness images.", surface_parameters },
    { "trim_sheet", run_trim_sheet, CHANGES_SCENE, "Make one material from several surfaces, for a whole kit of assets to share.", trim_sheet_parameters },
    { "assign", run_assign, CHANGES_SCENE, "Give faces a material.", assign_parameters },
    { "cutout", run_cutout, CHANGES_SCENE, "Make a see-through material: plants, cracks, stains and markings.", cutout_parameters },
    { "scatter", run_scatter, CHANGES_SCENE, "Spread leaves or grass over a shape, as flat cards lit as one soft mass.", scatter_parameters },
    { "decal", run_decal, CHANGES_SCENE, "Lay a sign, stain or crack over a surface, following its shape.", decal_parameters },
    { "skeleton", run_skeleton, CHANGES_SCENE, "Make joints, so that a game can move the asset.", skeleton_parameters },
    { "attach", run_attach, CHANGES_SCENE, "Let a skeleton move objects. Do this after shaping. Check it with render, using pose and mode weights.", attach_parameters },
    { "animate", run_animate, CHANGES_SCENE, "Make a clip that moves the joints of a skeleton. Look at it with render and 'clip'.", animate_parameters },
    { "boolean", run_boolean, CHANGES_SCENE, "Cut windows and holes, or fuse shapes. Let cutters stick out of the surface. The new faces are selected, for 'assign' or 'bevel' with 'last'.", boolean_parameters },
    { "shadow", run_shadow, CHANGES_SCENE, "Soft shadows in corners, stored in the vertices of every object. Costs no texture, so it suits trim sheets. Long faces need a few extra vertices, or the dark of a corner spreads along them.", shadow_parameters },
    { "bake", run_bake, CHANGES_SCENE, "Turn detail, shadows, wear and dirt into one set of textures. Do this last: later edits that add faces break it.", bake_parameters },
    { "uv", run_uv, CHANGES_SCENE, "Choose how textures wrap. Remembered and redone after later edits.", uv_parameters },
    { "inspect", run_inspect, 0, "Measure objects and list problems.", inspect_parameters },
    { "render", run_render, 0, "Draw a preview image.", render_parameters },
    { "export", run_export, 0, "Write a game-ready GLB with LODs and collision, and report it against mobile limits.", export_parameters },
    { "import", run_import, CHANGES_SCENE, "Add the models of a glTF file.", import_parameters },
    { "save_script", run_save_script, 0, "Save the commands that made this scene, to run or change later.", save_script_parameters },
    { "undo", run_undo, ALONE, "Go back to before the last list of commands that changed the scene. Send it alone in a list.", no_parameters },
    { "clear", run_clear, CHANGES_SCENE, "Start again with an empty scene.", no_parameters },
};
enum { COMMAND_COUNT = sizeof commands / sizeof *commands };

static const command *find_command(const char *name)
{
    for (int i = 0; i < COMMAND_COUNT; i++)
        if (!strcmp(commands[i].name, name))
            return &commands[i];
    return NULL;
}

static bool check_value(const parameter *p, const cJSON *value, const char *where)
{
    float ignored[4];
    const cJSON *item;
    switch (p->type) {
    case NUMBER:
    case INTEGER:
        if (!cJSON_IsNumber(value) || (p->type == INTEGER && value->valuedouble != floor(value->valuedouble)))
            return g3d_fail("%s'%s' must be a %snumber", where, p->name, p->type == INTEGER ? "whole " : "");
        if (!(value->valuedouble >= p->min && value->valuedouble <= p->max))
            return g3d_fail("%s'%s' is %g but must be from %g to %g", where, p->name, value->valuedouble, p->min, p->max);
        return true;
    case BOOLEAN: return cJSON_IsBool(value) || g3d_fail("%s'%s' must be true or false", where, p->name);
    case STRING: return cJSON_IsString(value) || g3d_fail("%s'%s' must be text", where, p->name);
    case CHOICE:
        return (cJSON_IsString(value) && choice(p->choices, value->valuestring) >= 0) ||
               g3d_fail("%s'%s' must be one of: %s", where, p->name, p->choices);
    case COLOR:
        return (cJSON_IsString(value) && parse_color(value->valuestring, ignored)) ||
               g3d_fail("%s'%s' must be a color like \"#a8743f\"", where, p->name);
    case VECTOR: return numbers(value, ignored, 3) || g3d_fail("%s'%s' must be [x, y, z]", where, p->name);
    case NAMES:
        if (cJSON_IsString(value))
            return true;
        cJSON_ArrayForEach(item, value) if (!cJSON_IsString(item)) return g3d_fail("%s'%s' must list names", where, p->name);
        return cJSON_GetArraySize(value) > 0 || g3d_fail("%s'%s' must be a name or a list of names", where, p->name);
    default: return true;
    }
}

static bool check_parameters(const char *op, const cJSON *c, const char *where)
{
    /* Items in the lists that some commands take are checked like commands. */
    bool item_of_list = true;
    const parameter *list = !strcmp(op, "strip") ? strip_parameters : !strcmp(op, "joint") ? joint_parameters
                            : !strcmp(op, "key") ? key_parameters : NULL;
    if (!list) {
        list = find_command(op)->parameters;
        item_of_list = false;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, c)
    {
        const parameter *p = list;
        while (p->name && strcmp(p->name, item->string))
            p++;
        if (!strcmp(item->string, "op") && !item_of_list)
            continue;
        if (!p->name) {
            char names[300] = "";
            for (p = list; p->name; p++) {
                strcat(names, p == list ? "" : ", ");
                strcat(names, p->name);
            }
            return g3d_fail("%s'%s' has no parameter '%s'; it accepts: %s", where, op, item->string, *names ? names : "none");
        }
        if (!check_value(p, item, where))
            return false;
    }
    for (const parameter *p = list; p->name; p++)
        if (p->required && !get(c, p->name))
            return g3d_fail("%s'%s' needs '%s'%s%s", where, op, p->name, p->choices ? ", one of: " : "",
                            p->choices ? p->choices : "");
    return true;
}

/* ---- Running ---- */

g3d_session g3d_session_new(const char *root, bool confined)
{
    g3d_session session = { 0 };
    session.log = cJSON_CreateArray();
    session.history = g3d_alloc(HISTORY_LIMIT, sizeof *session.history);
    session.root = root;
    session.confined = confined;
    return session;
}

static void drop_previews(g3d_session *session)
{
    for (int i = 0; i < session->preview_count; i++)
        free(session->previews[i].png);
    session->preview_count = 0;
}

void g3d_session_free(g3d_session *session)
{
    g3d_scene_free(&session->scene);
    for (int i = 0; i < session->history_count; i++)
        g3d_scene_free(&session->history[i].scene);
    drop_previews(session);
    free(session->previews);
    free(session->history);
    cJSON_Delete(session->log);
}

static bool run_one(g3d_session *session, const cJSON *c, int total, cJSON *results, int *flags)
{
    const cJSON *op = get(c, "op");
    if (!cJSON_IsObject(c) || !cJSON_IsString(op))
        return g3d_fail("each command must be an object with \"op\", such as {\"op\": \"add\", ...}");
    const command *command = find_command(op->valuestring);
    if (!command) {
        char names[600] = "";
        for (int i = 0; i < COMMAND_COUNT; i++) {
            strcat(names, i ? ", " : "");
            strcat(names, commands[i].name);
        }
        return g3d_fail("there is no command '%s'; the commands are: %s", op->valuestring, names);
    }
    if (command->flags & ALONE && total > 1)
        return g3d_fail("'%s' must be the only command in the list", command->name);
    if (!check_parameters(command->name, c, ""))
        return false;
    cJSON *result = cJSON_CreateObject();
    cJSON_AddItemToArray(results, result);
    cJSON_AddStringToObject(result, "op", command->name);
    if (!command->run(session, c, result))
        return false;
    *flags |= command->flags;
    if (command->flags & CHANGES_SCENE)
        cJSON_AddItemToArray(session->log, cJSON_Duplicate(c, true));
    return true;
}

cJSON *g3d_run(g3d_session *session, const cJSON *list)
{
    cJSON *answer = cJSON_CreateObject(), *results = cJSON_CreateArray();
    drop_previews(session);
    int total = cJSON_GetArraySize(list), index = 0, flags = 0;
    g3d_snapshot before = { g3d_scene_clone(&session->scene), cJSON_GetArraySize(session->log) };
    bool ok = (cJSON_IsArray(list) && total > 0) || g3d_fail("expected a list of commands");
    const cJSON *c = ok ? list->child : NULL;
    for (; ok && c; c = c->next, index++)
        if (!run_one(session, c, total, results, &flags)) {
            ok = false;
            break;
        }
    cJSON_AddBoolToObject(answer, "ok", ok);
    if (ok) {
        cJSON_AddItemToObject(answer, "results", results);
        if (flags & CHANGES_SCENE) {
            if (session->history_count == HISTORY_LIMIT) {
                g3d_scene_free(&session->history[0].scene);
                memmove(session->history, session->history + 1, (HISTORY_LIMIT - 1) * sizeof *session->history);
                session->history_count--;
            }
            session->history[session->history_count++] = before;
        } else {
            g3d_scene_free(&before.scene);
        }
        return answer;
    }
    cJSON_Delete(results);
    drop_previews(session);
    if (c) {
        cJSON_AddNumberToObject(answer, "failed_command", index);
        if (cJSON_IsString(get(c, "op")))
            cJSON_AddStringToObject(answer, "op", get(c, "op")->valuestring);
    }
    cJSON_AddStringToObject(answer, "error", g3d_error());
    cJSON_AddStringToObject(answer, "scene", "unchanged: no command in this list took effect");
    g3d_scene_free(&session->scene);
    session->scene = before.scene;
    set_log_size(session->log, before.log_size);
    return answer;
}

/* ---- Help ---- */

typedef struct { char *data; int size, capacity; } text;

static void append(text *t, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int length = vsnprintf(NULL, 0, format, args);
    va_end(args);
    G3D_RESERVE(t->data, t->capacity, t->size + length + 1);
    va_start(args, format);
    vsnprintf(t->data + t->size, (size_t)length + 1, format, args);
    va_end(args);
    t->size += length;
}

char *g3d_help(const char *name)
{
    static const char *const types[] = { "number", "whole number", "true/false", "text", "", "color", "[x, y, z]", "name(s)", "" };
    text t = { 0 };
    if (!name) {
        /* One line each. An asterisk marks what is required. */
        for (int i = 0; i < COMMAND_COUNT; i++) {
            append(&t, "%s(", commands[i].name);
            for (const parameter *p = commands[i].parameters; p->name; p++)
                append(&t, "%s%s%s", p == commands[i].parameters ? "" : ", ", p->name, p->required ? "*" : "");
            append(&t, ") %s\n", commands[i].help);
        }
        return t.data;
    }
    const command *command = find_command(name);
    if (!command)
        return NULL;
    append(&t, "%s: %s\n", command->name, command->help);
    for (const parameter *p = command->parameters; p->name; p++) {
        append(&t, "  %s", p->name);
        if (p->choices || *types[p->type])
            append(&t, " (%s)", p->choices ? p->choices : types[p->type]);
        append(&t, "%s", p->required ? " required" : "");
        if (*p->help)
            append(&t, ": %s", p->help);
        append(&t, "\n");
    }
    return t.data;
}

cJSON *g3d_command_names(void)
{
    cJSON *names = cJSON_CreateArray();
    for (int i = 0; i < COMMAND_COUNT; i++)
        cJSON_AddItemToArray(names, cJSON_CreateString(commands[i].name));
    return names;
}
