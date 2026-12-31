/* Run with ctest. Prints each failed check and returns how many there were. */
#include "commands.h"
#include "animation.h"
#include "bake.h"
#include "gltf.h"
#include "render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
    ((condition) ? (void)0 : (void)(failures++, printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #condition)))
#define NEAR(a, b, tolerance) CHECK(fabs((double)(a) - (double)(b)) <= (tolerance))

static void check_solid(const char *name, g3d_mesh *mesh, double volume, double tolerance)
{
    g3d_check check = g3d_mesh_check(mesh);
    if (check.open_edges || check.bad_edges || check.degenerate_faces || fabs(check.volume - volume) > tolerance) {
        failures++;
        printf("%s: open %d, bad %d, degenerate %d, volume %g (expected %g)\n", name, check.open_edges, check.bad_edges,
               check.degenerate_faces, check.volume, volume);
    }
    g3d_mesh_free(mesh);
}

static void test_shapes(void)
{
    g3d_mesh m = g3d_mesh_new();
    g3d_shape_box(&m, g3d_v3(1, 2, 3));
    check_solid("box", &m, 6, 1e-5);
    g3d_shape_icosphere(&m, 1, 4);
    check_solid("icosphere", &m, 4.18879, 0.05);
    g3d_shape_torus(&m, 1, 0.25f, 64, 32);
    check_solid("torus", &m, 2 * 9.8696 * 0.0625, 0.02);
    const g3d_vec2 cylinder[2] = { { 1, 0 }, { 1, 2 } }, cone[2] = { { 1, 0 }, { 0, 3 } }, down[2] = { { 1, 2 }, { 1, 0 } };
    CHECK(g3d_shape_lathe(&m, cylinder, 2, 128, false));
    check_solid("cylinder", &m, 6.28319, 0.01);
    CHECK(g3d_shape_lathe(&m, cone, 2, 128, false));
    check_solid("cone", &m, 3.14159, 0.01);
    CHECK(g3d_shape_lathe(&m, down, 2, 128, false));
    check_solid("downward profile", &m, 6.28319, 0.01);
    const g3d_vec2 hoop[4] = { { 1, 0 }, { 1.1f, 0 }, { 1.1f, 0.1f }, { 1, 0.1f } };
    CHECK(g3d_shape_lathe(&m, hoop, 4, 128, true));
    check_solid("hoop", &m, 3.14159 * 0.21 * 0.1, 0.001);
    const g3d_vec3 path[4] = { { 0, 0, 0 }, { 0, 1, 0 }, { 0.5f, 2, 0 }, { 1, 2, 1 } };
    const float radii[4] = { 0.2f, 0.2f, 0.1f, 0 };
    CHECK(g3d_shape_tube(&m, path, radii, 4, 12));
    CHECK(g3d_mesh_volume(&m) > 0);
    check_solid("tube", &m, g3d_mesh_volume(&m), 0);
    /* An L, which is concave, in both directions. */
    g3d_vec2 outline[6] = { { 0, 0 }, { 2, 0 }, { 2, 1 }, { 1, 1 }, { 1, 2 }, { 0, 2 } };
    CHECK(g3d_shape_prism(&m, outline, 6, 0.5f));
    int triangles[12];
    double area = 0;
    for (int f = 0; f < m.face_count; f++) {
        if (m.faces[f].count != 6)
            continue;
        g3d_face_triangulate(&m, f, triangles);
        for (int t = 0; t < 12; t += 3) {
            g3d_vec3 p[3];
            for (int i = 0; i < 3; i++)
                p[i] = m.verts[m.corners[m.faces[f].first + triangles[t + i]].vertex];
            g3d_vec3 n = g3d_cross(g3d_sub(p[1], p[0]), g3d_sub(p[2], p[0]));
            CHECK(g3d_dot(n, g3d_face_normal(&m, f)) > 0);
            area += g3d_length(n) / 2;
        }
    }
    NEAR(area, 6, 1e-4);
    check_solid("prism", &m, 1.5, 1e-5);
    g3d_vec2 crossed[4] = { { 0, 0 }, { 1, 1 }, { 1, 0 }, { 0, 1 } };
    CHECK(!g3d_shape_prism(&m, crossed, 4, 1));
    g3d_mesh_free(&m);
}

static void select_all(g3d_mesh *mesh)
{
    for (int f = 0; f < mesh->face_count; f++)
        mesh->faces[f].selected = true;
}

static void test_edits(void)
{
    g3d_mesh m = g3d_mesh_new();
    g3d_shape_box(&m, g3d_v3(1, 1, 1));
    for (int f = 0; f < m.face_count; f++)
        m.faces[f].selected = g3d_face_normal(&m, f).y > 0.9f;
    CHECK(g3d_extrude(&m, 1, NULL, 1) == 1);
    CHECK(g3d_inset(&m, 0.25f, -0.5f)); /* chained on the new top; the border slopes */
    check_solid("extrude and inset", &m, 2 - 0.5 / 3 * 1.75, 1e-5);

    g3d_shape_box(&m, g3d_v3(1, 1, 1));
    select_all(&m);
    g3d_extrude(&m, 0.5f, NULL, 1); /* outwards from every side keeps walls even */
    check_solid("extrude all", &m, 8, 1e-4);

    g3d_shape_box(&m, g3d_v3(1, 1, 1));
    select_all(&m);
    CHECK(!g3d_inset(&m, 0.6f, 0));
    g3d_mesh_free(&m);

    float amount = 0.1f;
    g3d_shape_box(&m, g3d_v3(1, 1, 1));
    select_all(&m);
    CHECK(g3d_bevel(&m, &amount, 30));
    CHECK(m.face_count == 6 + 12 + 8 && amount == 0.1f);
    /* 12 edge wedges, less what they share at the 8 corners. */
    check_solid("bevelled box", &m, 1 - 12 * 0.005 * 0.8 - 8 * (0.001 - 0.001 / 6), 1e-4);

    const g3d_vec2 profile[2] = { { 0.5f, 0 }, { 0.5f, 1 } };
    CHECK(g3d_shape_lathe(&m, profile, 2, 24, false));
    select_all(&m);
    amount = 0.05f;
    CHECK(g3d_bevel(&m, &amount, 30));
    CHECK(m.face_count == 26 + 48);
    CHECK(g3d_mesh_volume(&m) < 0.78 && g3d_mesh_volume(&m) > 0.74);
    select_all(&m);
    float again = 5; /* far too large, so it has to shrink */
    CHECK(g3d_bevel(&m, &again, 20) && again < 1);
    check_solid("bevelled cylinder", &m, g3d_mesh_volume(&m), 0);

    g3d_shape_box(&m, g3d_v3(1, 1, 1));
    CHECK(g3d_subdivide(&m, false) && m.face_count == 24);
    check_solid("flat subdivision", &m, 1, 1e-5);
    g3d_shape_box(&m, g3d_v3(1, 1, 1));
    CHECK(g3d_subdivide(&m, true) && g3d_subdivide(&m, true));
    CHECK(g3d_mesh_volume(&m) > 0.3 && g3d_mesh_volume(&m) < 0.8);
    check_solid("smooth subdivision", &m, g3d_mesh_volume(&m), 0);

    g3d_shape_box(&m, g3d_v3(1, 1, 1));
    for (int v = 0; v < m.vert_count; v++)
        m.verts[v].x += 0.5f;
    g3d_mirror(&m, 0, 0);
    CHECK(m.face_count == 10); /* the two faces in the middle are gone */
    check_solid("mirror", &m, 2, 1e-5);

    g3d_shape_icosphere(&m, 1, 3);
    g3d_roughen(&m, 0.1f, 0.5f, 3);
    g3d_twist(&m, 1, 90);
    g3d_taper(&m, 1, 0.5f);
    check_solid("deformed sphere", &m, g3d_mesh_volume(&m), 0);
}

static bool inside(g3d_vec2 p, const g3d_vec2 *t)
{
    float s[3];
    for (int i = 0; i < 3; i++) {
        g3d_vec2 a = t[i], b = t[(i + 1) % 3];
        s[i] = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
    }
    return (s[0] > 1e-9f && s[1] > 1e-9f && s[2] > 1e-9f) || (s[0] < -1e-9f && s[1] < -1e-9f && s[2] < -1e-9f);
}

static void test_uv(void)
{
    g3d_scene scene = { 0 };
    g3d_mesh m = g3d_mesh_new();
    const g3d_vec2 profile[4] = { { 0.3f, 0 }, { 0.6f, 0.3f }, { 0.3f, 0.8f }, { 0.5f, 1 } };
    g3d_shape_lathe(&m, profile, 4, 12, false);
    g3d_model model;
    g3d_scene_add_object(&scene, "vase", m);
    model = g3d_model_new(&scene, NULL);
    const g3d_part *part = &model.parts[0];
    int covered = 0;
    for (int i = 0; i < part->vertex_count; i++) {
        g3d_vec2 uv = part->vertices[i].uv;
        CHECK(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1);
    }
    for (int y = 0; y < 100; y++)
        for (int x = 0; x < 100; x++) {
            int hits = 0;
            for (int t = 0; t < part->index_count; t += 3) {
                g3d_vec2 uv[3];
                for (int i = 0; i < 3; i++)
                    uv[i] = part->vertices[part->indices[t + i]].uv;
                hits += inside(g3d_v2(((float)x + 0.51f) / 100, ((float)y + 0.52f) / 100), uv);
            }
            CHECK(hits <= 1);
            covered += hits;
        }
    CHECK(covered > 3000); /* uses a fair share of the texture */
    g3d_model_free(&model);

    g3d_strip strip = { "band", 0, 0.25f, 0.5f, 100 };
    g3d_scene_add_strip(&scene, strip);
    g3d_mesh *mesh = &scene.objects[0].mesh;
    for (int f = 0; f < mesh->face_count; f++)
        mesh->faces[f].strip = 0;
    mesh->uv_valid = false;
    g3d_mesh_update_uv(mesh, scene.strips);
    for (int c = 0; c < mesh->corner_count; c++)
        CHECK(mesh->corners[c].uv.y > 0.2499f && mesh->corners[c].uv.y < 0.5001f);
    g3d_scene_free(&scene);
}

static void test_textures(void)
{
    g3d_surface surface = { .pattern = G3D_PLANKS, .color = 0xffffff, .roughness = 0.5f, .bump = 0.5f, .repeat = 4, .seed = 1, .height = 1 };
    for (int pattern = G3D_ROUGH; pattern <= G3D_CHECKER; pattern++) {
        surface.pattern = (g3d_pattern)pattern;
        g3d_image *images[G3D_SET_COUNT], *decoded;
        g3d_surface_images("test", &surface, 1, 256, images);
        /* The step over the border must look like the steps inside. */
        double seam = 0, step = 0;
        const uint8_t *p = images[G3D_SET_COLOR]->pixels;
        for (int y = 0; y < 256; y++) {
            seam += abs(p[4 * (y * 256 + 255)] - p[4 * (y * 256)]);
            for (int x = 0; x < 255; x++)
                step += abs(p[4 * (y * 256 + x)] - p[4 * (y * 256 + x + 1)]) / 255.0;
        }
        CHECK(pattern == G3D_CHECKER || seam < 6 * step + 256);
        uint8_t *data;
        size_t size;
        int width, height;
        CHECK(g3d_image_encode(images[G3D_SET_COLOR], 100, &data, &size, &width, &height));
        CHECK(width == 64 && height == 64);
        CHECK(g3d_image_decode(data, size, "copy", &decoded) && decoded->width == 64);
        g3d_image_release(decoded);
        free(data);
        for (int i = 0; i < G3D_SET_COUNT; i++)
            g3d_image_release(images[i]);
    }
    g3d_image *none;
    CHECK(!g3d_image_decode((const uint8_t *)"not an image", 12, "bad", &none));
}

static void test_hull(void)
{
    g3d_mesh sphere = g3d_mesh_new(), hull = g3d_mesh_new();
    g3d_shape_icosphere(&sphere, 1, 3);
    CHECK(g3d_convex_hull(sphere.verts, sphere.vert_count, &hull));
    CHECK(hull.vert_count <= 26);
    CHECK(g3d_mesh_volume(&hull) > 2.5);
    for (int f = 0; f < hull.face_count; f++)
        for (int v = 0; v < hull.vert_count; v++) {
            g3d_vec3 corner = hull.verts[hull.corners[hull.faces[f].first].vertex];
            CHECK(g3d_dot(g3d_face_normal(&hull, f), g3d_sub(hull.verts[v], corner)) < 1e-3f);
        }
    check_solid("hull", &hull, g3d_mesh_volume(&hull), 0);
    g3d_mesh_free(&sphere);
    const g3d_vec3 flat[4] = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 } };
    CHECK(!g3d_convex_hull(flat, 4, &hull));
    g3d_mesh_free(&hull);
}

/* Runs a script and returns the answer; the caller deletes it. */
static cJSON *run(g3d_session *session, const char *script)
{
    cJSON *list = cJSON_Parse(script);
    CHECK(list != NULL);
    cJSON *answer = g3d_run(session, list);
    cJSON_Delete(list);
    return answer;
}

static void expect_ok(g3d_session *session, const char *script)
{
    cJSON *answer = run(session, script);
    if (!cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok"))) {
        failures++;
        printf("expected success but got: %s\n  %s\n", cJSON_GetObjectItem(answer, "error")->valuestring, script);
    }
    cJSON_Delete(answer);
}

static void expect_error(g3d_session *session, const char *script, const char *message)
{
    int objects = session->scene.object_count;
    cJSON *answer = run(session, script), *error = cJSON_GetObjectItem(answer, "error");
    if (!error || !strstr(error->valuestring, message)) {
        failures++;
        printf("expected '%s' but got: %s\n  %s\n", message, error ? error->valuestring : "success", script);
    }
    CHECK(session->scene.object_count == objects);
    cJSON_Delete(answer);
}

static void test_commands(void)
{
    g3d_session s = g3d_session_new(".", true);
    expect_error(&s, "[]", "expected a list");
    expect_error(&s, "[{\"op\":\"explode\"}]", "the commands are: add");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\"}]", "needs 'shape', one of: box");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\",\"sise\":[1,1,1]}]", "no parameter 'sise'");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"sphere\",\"segments\":1}]", "must be from 3 to 256");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"sphere\",\"segments\":4.5}]", "whole number");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\",\"size\":[1,0,1]}]", "above 0");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\",\"at\":[1,1e30,1]}]", "must be [x, y, z]");
    expect_error(&s, "[{\"op\":\"render\"}]", "empty");
    expect_error(&s, "[{\"op\":\"undo\"}]", "nothing to undo");
    /* The first command is fine, but nothing may stay. */
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\"},{\"op\":\"bevel\",\"object\":\"b\",\"amount\":1}]",
                 "no object 'b'; the scene has: a");

    expect_ok(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\"}]");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\"}]", "already used");
    expect_error(&s, "[{\"op\":\"inset\",\"object\":\"a\",\"select\":\"top\",\"amount\":2}]", "too large");
    expect_error(&s, "[{\"op\":\"inset\",\"object\":\"a\",\"select\":\"roof\",\"amount\":0.1}]", "cannot be 'roof'");
    expect_error(&s, "[{\"op\":\"inset\",\"object\":\"a\",\"select\":{\"up\":1},\"amount\":0.1}]", "no condition 'up'");
    expect_error(&s, "[{\"op\":\"inset\",\"object\":\"a\",\"select\":{\"min\":[5,5,5]},\"amount\":0.1}]", "no face");
    expect_error(&s, "[{\"op\":\"material\",\"name\":\"m\",\"color\":\"red\"}]", "like \"#a8743f\"");
    expect_error(&s, "[{\"op\":\"assign\",\"material\":\"m\"}]", "no material 'm'");
    expect_error(&s, "[{\"op\":\"import\",\"file\":\"../secret.glb\"}]", "outside the project folder");
    expect_error(&s, "[{\"op\":\"export\",\"file\":\"/tmp/a.glb\"}]", "outside the project folder");
    expect_error(&s, "[{\"op\":\"export\",\"file\":\"a.glb\",\"textures\":\"../up\"}]", "'textures' must be");
    expect_error(&s, "[{\"op\":\"material\",\"name\":\"m\",\"color_map\":\"missing.png\"}]", "cannot open");

    expect_ok(&s, "[{\"op\":\"inset\",\"object\":\"a\",\"select\":\"top\",\"amount\":0.2},"
                  "{\"op\":\"extrude\",\"object\":\"a\",\"select\":\"last\",\"distance\":-0.5}]");
    CHECK(s.scene.objects[0].mesh.face_count == 14);
    NEAR(g3d_mesh_volume(&s.scene.objects[0].mesh), 1 - 0.36 * 0.5, 1e-4);
    CHECK(cJSON_GetArraySize(s.log) == 3);
    expect_ok(&s, "[{\"op\":\"undo\"}]");
    CHECK(s.scene.objects[0].mesh.face_count == 6 && cJSON_GetArraySize(s.log) == 1);
    g3d_session_free(&s);

    CHECK(g3d_path_is_inside("a/b..c/d.png") && !g3d_path_is_inside("a/../b") && !g3d_path_is_inside("C:a") &&
          !g3d_path_is_inside("a\\..\\b") && !g3d_path_is_inside(".. /b"));
}

static double result_number(const cJSON *answer, int result, const char *list, int index, const char *key)
{
    const cJSON *item = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(answer, "results"), result), list);
    item = cJSON_GetObjectItem(cJSON_GetArrayItem(item, index), key);
    return item ? item->valuedouble : -1;
}

static void test_export(void)
{
    g3d_session s = g3d_session_new("test_output", true);
    cJSON *answer = run(&s,
        "[{\"op\":\"trim_sheet\",\"name\":\"kit\",\"size\":128,\"strips\":[{\"name\":\"wood\",\"pattern\":\"planks\"},"
        "{\"name\":\"iron\",\"pattern\":\"metal\"}]},"
        "{\"op\":\"add\",\"name\":\"ball\",\"shape\":\"sphere\",\"radius\":1,\"segments\":32},"
        "{\"op\":\"assign\",\"material\":\"kit\",\"strip\":\"wood\"},"
        "{\"op\":\"assign\",\"material\":\"kit\",\"strip\":\"iron\",\"select\":\"top\"},"
        "{\"op\":\"export\",\"file\":\"ball.glb\",\"max_triangles\":600,\"lods\":3},"
        "{\"op\":\"export\",\"file\":\"shared.glb\",\"textures\":\"textures\",\"pivot\":\"base\"},"
        "{\"op\":\"render\",\"file\":\"ball.png\",\"size\":64,\"view\":[\"front\",\"top\"],\"lod\":2,\"collision\":true}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    double before = 601;
    for (int i = 0; i < 4; i++) {
        double triangles = result_number(answer, 4, "lods", i, "triangles");
        CHECK(triangles > 0 && triangles < before);
        before = triangles;
    }
    double nearest = result_number(answer, 4, "lods", 0, "triangles");
    double full = result_number(answer, 5, "lods", 0, "triangles");
    cJSON_Delete(answer);
    CHECK(s.preview_count == 1 && s.previews[0].size > 100);

    /* What was written can be read back. */
    answer = run(&s, "[{\"op\":\"clear\"},{\"op\":\"import\",\"file\":\"ball.glb\"},{\"op\":\"import\",\"file\":\"shared.glb\"}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    CHECK(result_number(answer, 1, "objects", 0, "triangles") == nearest);
    CHECK(result_number(answer, 2, "objects", 0, "triangles") == full);
    cJSON_Delete(answer);
    CHECK(s.scene.object_count == 2 && s.scene.image_count == 6);
    if (s.scene.object_count == 2) {
        const g3d_mesh *mesh = &s.scene.objects[0].mesh;
        g3d_check check = g3d_mesh_check(mesh);
        CHECK(!check.open_edges && !check.bad_edges && check.volume > 3.5);
        CHECK(mesh->uv_method == G3D_UV_IMPORTED);
        NEAR(g3d_mesh_bounds(&s.scene.objects[1].mesh).min.y, 0, 1e-5);
    }
    /* Imported models can be edited and exported again. */
    expect_ok(&s, "[{\"op\":\"export\",\"file\":\"again.glb\",\"object\":\"shared\",\"max_triangles\":300}]");

    uint8_t *file;
    size_t size;
    CHECK(g3d_read_file("test_output/ball.glb", &file, &size));
    for (size_t cut = 0; cut < size; cut += size / 20) {
        g3d_scene scene = { 0 };
        cJSON *objects = cJSON_CreateArray(), *warnings = cJSON_CreateArray();
        CHECK(g3d_write_file("test_output/cut.glb", file, cut));
        CHECK(!g3d_gltf_read(&scene, "test_output/cut.glb", true, objects, warnings));
        cJSON_Delete(objects);
        cJSON_Delete(warnings);
        g3d_scene_free(&scene);
    }
    free(file);
    g3d_session_free(&s);
}

/* The average difference per channel, 0-255. */
static double image_difference(const g3d_image *a, const g3d_image *b)
{
    double sum = 0;
    size_t count = (size_t)a->width * (size_t)a->height * 4;
    if (a->width != b->width || a->height != b->height)
        return 255;
    for (size_t i = 0; i < count; i++)
        sum += abs(a->pixels[i] - b->pixels[i]);
    return sum / (double)count * 4 / 3;
}

/* A compressed file is smaller, looks the same when read back, and damaged ones are refused or read safely. */
static void test_compression(void)
{
    g3d_session s = g3d_session_new("test_output", true);
    cJSON *answer = run(&s,
        "[{\"op\":\"surface\",\"name\":\"planks\",\"pattern\":\"planks\",\"size\":128},"
        "{\"op\":\"add\",\"name\":\"ball\",\"shape\":\"sphere\",\"radius\":1,\"segments\":24},"
        "{\"op\":\"assign\",\"material\":\"planks\"},"
        "{\"op\":\"export\",\"file\":\"plain.glb\"},"
        "{\"op\":\"export\",\"file\":\"packed.glb\",\"compress\":\"all\"},"
        "{\"op\":\"export\",\"file\":\"packed_godot.glb\",\"compress\":\"textures\",\"layout\":\"godot\"}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    cJSON *results = cJSON_GetObjectItem(answer, "results");
    cJSON *plain = cJSON_GetArrayItem(results, 3), *packed = cJSON_GetArrayItem(results, 4);
    double plain_bytes = cJSON_GetNumberValue(cJSON_GetObjectItem(plain, "file_bytes"));
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItem(packed, "file_bytes")) < plain_bytes);
    /* The names in the two files differ in length. */
    NEAR(cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetObjectItem(packed, "without_compression"), "file_bytes")), plain_bytes, 32);
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItem(packed, "texture_memory_kb_on_phones"))
          < cJSON_GetNumberValue(cJSON_GetObjectItem(packed, "texture_memory_kb_uncompressed")));
    cJSON_Delete(answer);

    g3d_scene scenes[2] = { { 0 }, { 0 } };
    const char *paths[2] = { "test_output/plain.glb", "test_output/packed.glb" };
    for (int i = 0; i < 2; i++) {
        cJSON *objects = cJSON_CreateArray(), *warnings = cJSON_CreateArray();
        CHECK(g3d_gltf_read(&scenes[i], paths[i], true, objects, warnings));
        cJSON_Delete(objects);
        cJSON_Delete(warnings);
    }
    CHECK(scenes[0].image_count == 3 && scenes[1].image_count == 3);
    if (scenes[0].image_count == 3 && scenes[1].image_count == 3)
        for (int i = 0; i < 3; i++)
            CHECK(image_difference(scenes[0].images[i], scenes[1].images[i]) < 8);
    CHECK(scenes[0].object_count == 1 && scenes[1].object_count == 1);
    if (scenes[0].object_count == 1 && scenes[1].object_count == 1) {
        const g3d_mesh *a = &scenes[0].objects[0].mesh, *b = &scenes[1].objects[0].mesh;
        CHECK(g3d_mesh_triangles(a) == g3d_mesh_triangles(b));
        NEAR(g3d_mesh_check(a).volume, g3d_mesh_check(b).volume, 0.01);
        NEAR(g3d_mesh_bounds(a).max.y, g3d_mesh_bounds(b).max.y, 1e-3);
    }
    g3d_scene_free(&scenes[0]);
    g3d_scene_free(&scenes[1]);

    answer = run(&s, "[{\"op\":\"export\",\"file\":\"no.glb\",\"compress\":\"meshes\",\"layout\":\"godot\"}]");
    CHECK(!cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    cJSON_Delete(answer);

    uint8_t *file;
    size_t size;
    CHECK(g3d_read_file("test_output/packed.glb", &file, &size));
    for (size_t at = size / 40; at < size; at += size / 40) {
        g3d_scene scene = { 0 };
        cJSON *objects = cJSON_CreateArray(), *warnings = cJSON_CreateArray();
        uint8_t old = file[at];
        file[at] = (uint8_t)~old;
        CHECK(g3d_write_file("test_output/damaged.glb", file, size));
        g3d_gltf_read(&scene, "test_output/damaged.glb", true, objects, warnings);
        file[at] = old;
        CHECK(g3d_write_file("test_output/damaged.glb", file, at));
        CHECK(!g3d_gltf_read(&scene, "test_output/damaged.glb", true, objects, warnings));
        cJSON_Delete(objects);
        cJSON_Delete(warnings);
        g3d_scene_free(&scene);
    }
    free(file);
    g3d_session_free(&s);
}

/* What the quality test with ten assets led to: weathering, level bricks, two plants in one image, branches, and
   collision from other objects. */
static void test_quality(void)
{
    g3d_session s = g3d_session_new("test_output", true);
    expect_ok(&s, "[{\"op\":\"surface\",\"name\":\"steel\",\"pattern\":\"metal\",\"size\":128,\"patches\":0.4,\"patch_color\":\"#00ff00\"},"
        "{\"op\":\"surface\",\"name\":\"bricks\",\"pattern\":\"bricks\",\"size\":64},"
        "{\"op\":\"trim_sheet\",\"name\":\"kit\",\"size\":128,\"strips\":[{\"name\":\"a\",\"pattern\":\"bricks\"},{\"name\":\"b\",\"pattern\":\"rough\"}]},"
        "{\"op\":\"cutout\",\"name\":\"plants\",\"pattern\":\"leaves\",\"with\":\"grass\",\"size\":128},"
        "{\"op\":\"add\",\"name\":\"wall\",\"shape\":\"cylinder\",\"radius\":0.5,\"height\":2,\"segments\":12,\"at\":[3,1,0]},"
        "{\"op\":\"assign\",\"material\":\"kit\",\"strip\":\"a\",\"along\":\"around\"}]");
    /* The patches cover about the share that was asked for, and are not metal. */
    const g3d_image *color = s.scene.images[s.scene.materials[0].maps[G3D_MAP_COLOR]];
    const g3d_image *surface = s.scene.images[s.scene.materials[0].maps[G3D_MAP_SURFACE]];
    int green = 0;
    for (int i = 0; i < 128 * 128; i++)
        if (surface->pixels[4 * i + 2] < 128) {
            green++;
            CHECK(color->pixels[4 * i + 1] > color->pixels[4 * i]);
        }
    NEAR((float)green / (128 * 128), 0.4f, 0.06f);
    const g3d_mesh *wall = &s.scene.objects[0].mesh;
    for (int f = 0; f < wall->face_count; f++) {
        NEAR(wall->faces[f].along.y, 0, 1e-5);
        NEAR(g3d_dot(wall->faces[f].along, g3d_face_normal(wall, f)), 0, 1e-4);
    }

    expect_ok(&s, "[{\"op\":\"scatter\",\"name\":\"tufts\",\"object\":\"wall\",\"select\":\"top\",\"material\":\"plants\",\"plant\":\"grass\","
        "\"place\":\"stand\",\"count\":12,\"size\":0.3},"
        "{\"op\":\"add\",\"name\":\"cone\",\"shape\":\"cone\",\"radius\":1,\"height\":4,\"at\":[0,2,0]},"
        "{\"op\":\"scatter\",\"name\":\"pine\",\"object\":\"cone\",\"material\":\"plants\",\"place\":\"branch\",\"count\":60,\"size\":2}]");
    CHECK(s.scene.object_count == 3);
    if (s.scene.object_count == 3) {
        const g3d_mesh *tufts = &s.scene.objects[1].mesh;
        for (int c = 0; c < tufts->corner_count; c++)
            CHECK(tufts->corners[c].uv.y >= 0.5f - 1e-4f);
        g3d_bounds b = g3d_mesh_bounds(&s.scene.objects[2].mesh);
        CHECK(b.max.x < 1.4f && b.min.x > -1.4f && b.max.y < 4.4f && b.min.y > -0.6f);
    }

    cJSON *answer = run(&s, "[{\"op\":\"add\",\"name\":\"low\",\"shape\":\"box\",\"at\":[3,0.5,0]},"
        "{\"op\":\"export\",\"file\":\"wall.glb\",\"object\":\"wall\",\"collision\":\"box\",\"collision_from\":\"low\"}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    cJSON_Delete(answer);
    /* What agents that saw the engine for the first time stumbled over is now said in the result. */
    answer = run(&s, "[{\"op\":\"clear\"},{\"op\":\"surface\",\"name\":\"beam\",\"pattern\":\"wood\",\"size\":64},"
        "{\"op\":\"material\",\"name\":\"lamp\",\"emissive\":\"#ffffff\"},"
        "{\"op\":\"add\",\"name\":\"box\",\"shape\":\"box\"},{\"op\":\"assign\",\"material\":\"beam\"},"
        "{\"op\":\"assign\",\"material\":\"lamp\",\"select\":\"top\"},"
        "{\"op\":\"add\",\"name\":\"ball\",\"shape\":\"sphere\",\"at\":[0,2,0]},{\"op\":\"assign\",\"object\":\"ball\",\"material\":\"beam\"},"
        "{\"op\":\"shade\",\"object\":\"ball\",\"angle\":80},{\"op\":\"join\",\"object\":[\"box\",\"ball\"]},"
        "{\"op\":\"render\",\"size\":64,\"zoom\":4,\"target\":[0,2,0]},"
        "{\"op\":\"bake\",\"object\":\"box\",\"name\":\"baked\",\"size\":64,\"samples\":4}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    cJSON *results = cJSON_GetObjectItem(answer, "results");
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetArrayItem(results, 9), "warnings")) == 1);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetArrayItem(results, 11), "warnings")) == 1);
    cJSON_Delete(answer);
    /* Sixteen thin fins cannot survive with a quarter of the triangles. */
    answer = run(&s, "[{\"op\":\"clear\"},{\"op\":\"add\",\"name\":\"fin\",\"shape\":\"cylinder\",\"radius\":0.06,\"height\":1,\"segments\":6},"
        "{\"op\":\"array\",\"object\":\"fin\",\"count\":16,\"move\":[0.2,0,0]},{\"op\":\"export\",\"file\":\"fins.glb\",\"lods\":3}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(answer, "results"), 3), "warnings")) > 0);
    cJSON_Delete(answer);
    expect_ok(&s, "[{\"op\":\"clear\"},{\"op\":\"cutout\",\"name\":\"plants\",\"pattern\":\"leaves\",\"size\":64},"
        "{\"op\":\"add\",\"name\":\"wall\",\"shape\":\"box\"}]");
    static const char *const wrong[] = {
        "[{\"op\":\"trim_sheet\",\"name\":\"x\",\"strips\":[{\"name\":\"a\",\"pattern\":\"wood\",\"height\":0.01},{\"name\":\"b\",\"pattern\":\"wood\"}]}]",
        "[{\"op\":\"export\",\"file\":\"x.glb\",\"collision_from\":\"nothing\"}]",
        "[{\"op\":\"surface\",\"name\":\"x\",\"pattern\":\"rough\",\"patches\":2}]",
        "[{\"op\":\"cutout\",\"name\":\"x\",\"pattern\":\"cracks\",\"with\":\"grass\"}]",
        "[{\"op\":\"cutout\",\"name\":\"x\",\"pattern\":\"grass\",\"with\":\"grass\"}]",
        "[{\"op\":\"scatter\",\"name\":\"x\",\"object\":\"wall\",\"material\":\"plants\",\"plant\":\"needles\",\"count\":3,\"size\":1}]",
    };
    for (int i = 0; i < 6; i++) {
        answer = run(&s, wrong[i]);
        CHECK(!cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
        cJSON_Delete(answer);
    }
    g3d_session_free(&s);
}

static double boolean_volume(const char *first, const char *second, const char *type, int *triangles)
{
    g3d_session s = g3d_session_new("test_output", true);
    char script[600];
    snprintf(script, sizeof script, "[{\"op\":\"add\",\"name\":\"a\",%s},{\"op\":\"add\",\"name\":\"b\",%s},"
             "{\"op\":\"boolean\",\"object\":\"a\",\"with\":\"b\",\"type\":\"%s\"}]", first, second, type);
    expect_ok(&s, script);
    double volume = -1;
    if (s.scene.object_count == 1) {
        const g3d_mesh *mesh = &s.scene.objects[0].mesh;
        g3d_check check = g3d_mesh_check(mesh);
        CHECK(!check.open_edges && !check.bad_edges && !check.degenerate_faces);
        volume = check.volume;
        *triangles = g3d_mesh_triangles(mesh);
    }
    g3d_session_free(&s);
    return volume;
}

static void test_boolean(void)
{
    static const char cube[] = "\"shape\":\"box\"";
    static const struct { const char *second; double shared; } cases[] = {
        { "\"shape\":\"box\",\"at\":[0.5,0.5,0.5]", 0.125 },
        { "\"shape\":\"box\",\"at\":[0.5,0,0]", 0.5 },                                /* four flush sides */
        { "\"shape\":\"box\",\"size\":[0.5,0.5,0.5],\"at\":[0,0.25,0]", 0.125 },    /* flush lid */
        { "\"shape\":\"box\",\"size\":[0.5,2,0.5]", 0.25 },                         /* a hole right through */
        { "\"shape\":\"box\",\"size\":[0.5,0.5,0.5],\"at\":[0.25,0.25,0.25]", 0.125 }, /* sharing a corner */
        { "\"shape\":\"box\",\"rotate\":[0,45,0]", 0.8284271 },                    /* flush but turned */
        { "\"shape\":\"box\",\"size\":[0.5,0.5,0.5]", 0.125 },                      /* completely inside */
    };
    int triangles = 0;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        double second = i < 2 || i == 5 ? 1 : i == 3 ? 0.5 : 0.125;
        NEAR(boolean_volume(cube, cases[i].second, "subtract", &triangles), 1 - cases[i].shared, 1e-4);
        NEAR(boolean_volume(cube, cases[i].second, "union", &triangles), 1 + second - cases[i].shared, 1e-4);
        NEAR(boolean_volume(cube, cases[i].second, "intersect", &triangles), cases[i].shared, 1e-4);
    }
    /* Two boxes side by side leave no line where they meet. */
    NEAR(boolean_volume(cube, "\"shape\":\"box\",\"at\":[1,0,0]", "union", &triangles), 2, 1e-5);
    CHECK(triangles == 12);
    /* Overlapping pieces, and a cutter with several pieces, are handled one by one. */
    g3d_session s = g3d_session_new("test_output", true);
    expect_ok(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\"},{\"op\":\"array\",\"object\":\"a\",\"count\":3,\"move\":[0.5,0,0]},"
        "{\"op\":\"boolean\",\"object\":\"a\",\"type\":\"union\"}]");
    NEAR(g3d_mesh_volume(&s.scene.objects[0].mesh), 2, 1e-5);
    CHECK(g3d_mesh_triangles(&s.scene.objects[0].mesh) == 12);
    expect_ok(&s, "[{\"op\":\"clear\"},{\"op\":\"trim_sheet\",\"name\":\"t\",\"size\":64,\"strips\":[{\"name\":\"wall\",\"pattern\":\"bricks\"},{\"name\":\"iron\",\"pattern\":\"metal\"}]},"
        "{\"op\":\"add\",\"name\":\"wall\",\"shape\":\"box\",\"size\":[4,2,0.2]},"
        "{\"op\":\"assign\",\"material\":\"t\",\"strip\":\"wall\"},{\"op\":\"duplicate\",\"object\":\"wall\",\"name\":\"whole\"},"
        "{\"op\":\"add\",\"name\":\"hole\",\"shape\":\"box\",\"size\":[0.5,0.5,1],\"at\":[-1,0.2,0]},"
        "{\"op\":\"array\",\"object\":\"hole\",\"count\":2,\"move\":[2,0,0]},"
        "{\"op\":\"boolean\",\"object\":\"wall\",\"type\":\"subtract\",\"with\":\"hole\",\"keep\":true}]");
    CHECK(s.scene.object_count == 3);
    if (s.scene.object_count == 3) {
        g3d_mesh *wall = &s.scene.objects[0].mesh, *whole = &s.scene.objects[1].mesh;
        NEAR(g3d_mesh_volume(wall), 1.5, 1e-5);
        int walls = 0;
        for (int f = 0; f < wall->face_count; f++) {
            walls += wall->faces[f].selected;
            CHECK(wall->faces[f].material == 0 && wall->faces[f].strip == 0);
        }
        CHECK(walls == 8);
        /* The bricks around the holes stay where they were. */
        g3d_mesh_update_uv(wall, s.scene.strips);
        g3d_mesh_update_uv(whole, s.scene.strips);
        for (int f = 0; f < wall->face_count; f++)
            for (int i = 0; i < wall->faces[f].count && g3d_face_normal(wall, f).z > 0.9f; i++) {
                const g3d_corner *a = &wall->corners[wall->faces[f].first + i];
                for (int k = 0; k < whole->corner_count; k++)
                    if (g3d_length(g3d_sub(wall->verts[a->vertex], whole->verts[whole->corners[k].vertex])) < 1e-5f) {
                        int g = 0;
                        while (k >= whole->faces[g].first + whole->faces[g].count)
                            g++;
                        if (g3d_face_normal(whole, g).z > 0.9f)
                            NEAR(a->uv.y, whole->corners[k].uv.y, 1e-4);
                    }
            }
    }
    expect_error(&s, "[{\"op\":\"boolean\",\"object\":\"wall\",\"type\":\"subtract\"}]", "name the other objects");
    expect_error(&s, "[{\"op\":\"boolean\",\"object\":\"hole\",\"type\":\"subtract\",\"with\":\"hole\"}]", "cannot include");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"p\",\"shape\":\"plane\"},{\"op\":\"boolean\",\"object\":\"wall\",\"type\":\"subtract\",\"with\":\"p\"}]",
                 "not a closed shape");
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"big\",\"shape\":\"box\",\"size\":[9,9,9]},{\"op\":\"boolean\",\"object\":\"wall\",\"type\":\"subtract\",\"with\":\"big\"}]",
                 "nothing would be left");
    /* Shapes that only touch along an edge cannot be joined into a solid. */
    expect_error(&s, "[{\"op\":\"clear\"},{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\"},{\"op\":\"add\",\"name\":\"b\",\"shape\":\"box\",\"at\":[1,1,0]},"
        "{\"op\":\"boolean\",\"object\":\"a\",\"type\":\"union\",\"with\":\"b\"}]", "closed shape");
    g3d_session_free(&s);
}

static double visible_share(const uint8_t *pixels, int count)
{
    int seen = 0;
    for (int i = 0; i < count; i++)
        seen += pixels[4 * i + 3] >= 128;
    return (double)seen / count;
}

static void test_cards(void)
{
    g3d_session s = g3d_session_new("test_output", true);
    static const char *const patterns[] = { "leaves", "needles", "grass", "cracks", "stain", "stripes", "arrow" };
    char text[600];
    for (int i = 0; i < 7; i++) {
        snprintf(text, sizeof text, "[{\"op\":\"cutout\",\"name\":\"%s\",\"pattern\":\"%s\",\"size\":128}]", patterns[i], patterns[i]);
        expect_ok(&s, text);
        const g3d_image *image = s.scene.images[s.scene.materials[i].maps[G3D_MAP_COLOR]];
        double share = visible_share(image->pixels, 128 * 128);
        CHECK(share > 0.01 && share < 0.9);
    }
    /* Leaves keep their size when the image is made smaller. */
    const g3d_image *leaves = s.scene.images[s.scene.materials[0].maps[G3D_MAP_COLOR]];
    uint8_t *data;
    size_t size;
    int width, height;
    g3d_image *small = NULL;
    CHECK(g3d_image_encode(leaves, 16, &data, &size, &width, &height) && width == 16);
    CHECK(g3d_image_decode(data, size, "small", &small));
    free(data);
    if (small)
        NEAR(visible_share(small->pixels, 256), visible_share(leaves->pixels, 128 * 128), 0.06);
    g3d_image_release(small);

    expect_ok(&s, "[{\"op\":\"material\",\"name\":\"bark\",\"color\":\"#5a4632\"},"
        "{\"op\":\"add\",\"name\":\"trunk\",\"shape\":\"cylinder\",\"radius\":0.1,\"height\":2,\"at\":[0,1,0]},"
        "{\"op\":\"assign\",\"object\":\"trunk\",\"material\":\"bark\"},"
        "{\"op\":\"add\",\"name\":\"ball\",\"shape\":\"icosphere\",\"at\":[0,2.5,0],\"radius\":1},"
        "{\"op\":\"scatter\",\"name\":\"crown\",\"object\":\"ball\",\"material\":\"leaves\",\"count\":40,\"size\":0.8}]");
    CHECK(s.scene.object_count == 2);
    g3d_mesh *crown = &s.scene.objects[1].mesh;
    CHECK(crown->face_count == 80);
    g3d_vec3 *normals = g3d_mesh_normals(crown);
    for (int f = 0; f < crown->face_count; f++)
        for (int i = 0; i < crown->faces[f].count; i++) {
            int c = crown->faces[f].first + i;
            g3d_vec2 uv = crown->corners[c].uv;
            CHECK(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1);
            CHECK(g3d_dot(normals[c], g3d_face_normal(crown, f)) > 0); /* no dark backs */
        }
    free(normals);

    /* Joined to the trunk, the cards keep their UVs and the trunk stays solid. */
    g3d_vec2 before = crown->corners[7].uv;
    int first = s.scene.objects[0].mesh.corner_count;
    expect_ok(&s, "[{\"op\":\"join\",\"object\":[\"trunk\",\"crown\"]},{\"op\":\"uv\",\"object\":\"trunk\",\"method\":\"box\",\"scale\":0.3}]");
    g3d_mesh *tree = &s.scene.objects[0].mesh;
    NEAR(tree->corners[first + 7].uv.x, before.x, 1e-6);
    NEAR(tree->corners[first + 7].uv.y, before.y, 1e-6);
    g3d_model nearest = g3d_model_new(&s.scene, NULL), less = g3d_model_reduced(&s.scene, NULL, g3d_model_triangles(&nearest) / 2, 1, NULL);
    CHECK(less.part_count == 2);
    CHECK(g3d_model_triangles(&less) < 0.65 * g3d_model_triangles(&nearest));
    CHECK(g3d_model_triangles(&less) > 0.35 * g3d_model_triangles(&nearest));
    g3d_model_free(&less);
    g3d_model_free(&nearest);

    /* The far-away picture is a last version, and stays out of the scene. */
    int images = s.scene.image_count;
    expect_ok(&s, "[{\"op\":\"export\",\"file\":\"tree.glb\",\"lods\":1,\"impostor\":true,\"impostor_size\":64},"
                  "{\"op\":\"render\",\"size\":64,\"impostor\":true}]");
    CHECK(s.scene.image_count == images);
    cJSON *result = run(&s, "[{\"op\":\"export\",\"file\":\"tree.glb\",\"lods\":1,\"impostor\":true,\"impostor_size\":64}]");
    const cJSON *entry = cJSON_GetArrayItem(cJSON_GetObjectItem(result, "results"), 0);
    const cJSON *lods = cJSON_GetObjectItem(entry, "lods"), *see = cJSON_GetArrayItem(cJSON_GetObjectItem(entry, "see_through"), 0);
    CHECK(cJSON_GetArraySize(lods) == 3);
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(lods, 2), "triangles")) == 8);
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItem(see, "empty_share")) > 0.2);
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItem(see, "empty_share")) < 0.7);
    cJSON_Delete(result);

    /* A picture of a solid block fills its frame and keeps its colour. */
    expect_ok(&s, "[{\"op\":\"clear\"},{\"op\":\"material\",\"name\":\"red\",\"color\":\"#c03020\"},{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\",\"size\":[1,2,3]},"
                  "{\"op\":\"assign\",\"material\":\"red\"}]");
    g3d_model block = g3d_model_new(&s.scene, NULL), far = g3d_far_picture(&s.scene, &block, "far", 64);
    g3d_bounds bounds = g3d_model_bounds(&far);
    NEAR(bounds.max.y, 1, 1e-5);
    NEAR(bounds.max.z, 1.5, 1e-5);
    const g3d_image *picture = s.scene.images[s.scene.materials[1].maps[G3D_MAP_COLOR]];
    const uint8_t *middle = picture->pixels + 4 * (16 * 64 + 16), *border = picture->pixels;
    CHECK(abs(middle[0] - 0xc0) < 3 && abs(middle[1] - 0x30) < 3 && middle[3] == 255 && border[3] == 0);
    g3d_model_free(&far);
    g3d_model_free(&block);

    /* A decal around a corner covers both sides, just above them. */
    expect_ok(&s, "[{\"op\":\"clear\"},{\"op\":\"cutout\",\"name\":\"m\",\"pattern\":\"arrow\",\"size\":64},{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\"},"
        "{\"op\":\"decal\",\"name\":\"flat\",\"object\":\"a\",\"material\":\"m\",\"at\":[0.1,0,0.5],\"size\":[0.4,0.2],\"offset\":0.01},"
        "{\"op\":\"decal\",\"name\":\"bent\",\"object\":\"a\",\"material\":\"m\",\"at\":[0.5,0,0.5],\"direction\":[1,0,1],\"size\":[0.4,0.2],\"offset\":0.01}]");
    if (s.scene.object_count == 3) {
        g3d_mesh *flat = &s.scene.objects[1].mesh, *bent = &s.scene.objects[2].mesh;
        g3d_bounds b = g3d_mesh_bounds(flat);
        NEAR(b.min.x, -0.1, 1e-5);
        NEAR(b.max.x, 0.3, 1e-5);
        NEAR(b.min.z, 0.51, 1e-5);
        NEAR(b.max.y, 0.1, 1e-5);
        double area = 0;
        for (int f = 0; f < flat->face_count; f++) {
            area += g3d_length(g3d_face_area_normal(flat, f)) / 2;
            for (int i = 0; i < flat->faces[f].count; i++) {
                const g3d_corner *c = &flat->corners[flat->faces[f].first + i];
                NEAR(c->uv.x, (flat->verts[c->vertex].x + 0.1) / 0.4, 1e-4);
                NEAR(c->uv.y, (0.1 - flat->verts[c->vertex].y) / 0.2, 1e-4);
            }
        }
        NEAR(area, 0.08, 1e-5);
        bool front = false, right = false;
        for (int f = 0; f < bent->face_count; f++) {
            front = front || g3d_face_normal(bent, f).z > 0.99f;
            right = right || g3d_face_normal(bent, f).x > 0.99f;
        }
        CHECK(front && right);
    }
    expect_error(&s, "[{\"op\":\"decal\",\"name\":\"x\",\"object\":\"a\",\"material\":\"m\",\"at\":[5,5,5],\"size\":[1,1]}]", "does not reach");
    expect_error(&s, "[{\"op\":\"decal\",\"name\":\"x\",\"object\":\"a\",\"material\":\"m\",\"at\":[0,0,0.5],\"size\":[1]}]", "size");
    expect_error(&s, "[{\"op\":\"decal\",\"name\":\"x\",\"object\":\"a\",\"material\":\"no\",\"at\":[0,0,0.5],\"size\":[1,1]}]", "no material");
    expect_error(&s, "[{\"op\":\"bake\",\"object\":\"flat\",\"name\":\"x\"}]", "leaves or decals");
    expect_error(&s, "[{\"op\":\"boolean\",\"object\":\"a\",\"with\":\"flat\",\"type\":\"subtract\"}]", "leaves or decals");
    expect_error(&s, "[{\"op\":\"material\",\"name\":\"p\"},{\"op\":\"scatter\",\"name\":\"x\",\"object\":\"a\",\"material\":\"p\",\"count\":2,\"size\":1}]", "see-through");
    expect_error(&s, "[{\"op\":\"scatter\",\"name\":\"a\",\"object\":\"a\",\"material\":\"m\",\"count\":2,\"size\":1}]", "a");
    expect_error(&s, "[{\"op\":\"export\",\"file\":\"x.glb\",\"impostor\":true,\"impostor_size\":100}]", "size");
    g3d_session_free(&s);
}

/* Largest distance from the axis of a bent arm to its surface. */
static float bent_reach(const g3d_model *arm, const g3d_scene *scene)
{
    g3d_pose *pose = g3d_pose_new(scene);
    pose[2].turn = g3d_quat_from_degrees(g3d_v3(0, 0, 90));
    g3d_matrix joints[3];
    g3d_pose_matrices(scene, pose, joints);
    free(pose);
    g3d_model posed = g3d_model_clone(arm);
    float most = 0;
    g3d_model_pose(&posed, joints);
    for (int p = 0; p < posed.part_count; p++)
        for (int i = 0; i < posed.parts[p].index_count; i += 3) {
            g3d_vec3 center = { 0, 0, 0 };
            for (int k = 0; k < 3; k++)
                center = g3d_add(center, g3d_mul(posed.parts[p].vertices[posed.parts[p].indices[i + k]].position, 1 / 3.0f));
            /* The arm runs along X to the elbow at 1, and then up. */
            float first = hypotf(center.y, center.z) + fmaxf(center.x - 1, 0), second = hypotf(center.x - 1, center.z) + fmaxf(-center.y, 0);
            most = fmaxf(most, fminf(first, second));
        }
    g3d_model_free(&posed);
    return most;
}

static void test_skeleton(void)
{
    g3d_session s = g3d_session_new("test_output", true);
    expect_error(&s, "[{\"op\":\"add\",\"name\":\"a\",\"shape\":\"box\"},{\"op\":\"attach\"}]", "skeleton");
    expect_ok(&s, "[{\"op\":\"add\",\"name\":\"arm\",\"shape\":\"tube\",\"segments\":12,\"radius\":0.15,\"points\":[[0,0,0],[0.2,0,0],[0.4,0,0],"
        "[0.6,0,0],[0.7,0,0],[0.8,0,0],[0.9,0,0],[1,0,0],[1.1,0,0],[1.2,0,0],[1.3,0,0],[1.4,0,0],[1.6,0,0],[1.8,0,0],[2,0,0]]},"
        "{\"op\":\"skeleton\",\"joints\":[{\"name\":\"root\",\"at\":[-1,0,0],\"bone\":false},{\"name\":\"arm\",\"parent\":\"root\",\"at\":[0,0,0]},"
        "{\"name\":\"elbow\",\"parent\":\"arm\",\"at\":[1,0,0],\"tail\":[2,0,0]}]},{\"op\":\"attach\"}]");
    g3d_object *arm = &s.scene.objects[0];
    CHECK(arm->root == 0 && s.scene.joint_count == 3);
    g3d_skin *skin = g3d_skin_object(&s.scene, arm);
    for (int v = 0; v < arm->mesh.vert_count; v++) {
        int sum = 0, elbow = 0;
        for (int k = 0; k < 4; k++) {
            sum += skin[v].weight[k];
            elbow += skin[v].joint[k] == 2 ? skin[v].weight[k] : 0;
            CHECK(!k || skin[v].weight[k] <= skin[v].weight[k - 1]);
            CHECK(!skin[v].weight[k] || skin[v].joint[k]); /* the root is not a bone */
        }
        CHECK(sum == 255);
        float x = arm->mesh.verts[v].x;
        if (fabsf(x - 1) < 0.01f)
            NEAR(elbow, 127, 12);
        if (x < 0.5f || x > 1.5f)
            NEAR(elbow, x < 1 ? 0 : 255, 8);
    }
    free(skin);

    /* Seven rows around a straight elbow look useless, but it needs some to bend. */
    g3d_model near = g3d_model_new(&s.scene, NULL), far = g3d_model_reduced(&s.scene, NULL, g3d_model_triangles(&near) / 4, 0.04f, NULL);
    CHECK(g3d_model_triangles(&far) < g3d_model_triangles(&near) * 0.6);
    CHECK(bent_reach(&near, &s.scene) < 0.17f);
    CHECK(bent_reach(&far, &s.scene) < 0.21f);
    int bent = 0;
    for (int v = 0; v < far.parts[0].vertex_count; v++)
        bent += far.parts[0].vertices[v].skin.weight[1] > 40;
    CHECK(bent > 3);
    g3d_model_free(&near);
    g3d_model_free(&far);

    /* Joints and weights come back the same from a file, also with its pivot moved. */
    expect_ok(&s, "[{\"op\":\"attach\",\"select\":{\"direction\":[1,0,0],\"angle\":5},\"weights\":{\"arm\":1,\"elbow\":3}},"
        "{\"op\":\"export\",\"file\":\"arm.glb\",\"pivot\":\"base\",\"layout\":\"godot\"},"
        "{\"op\":\"render\",\"size\":64,\"pose\":{\"elbow\":[0,0,90]},\"joints\":true,\"mode\":\"weights\"},"
        "{\"op\":\"clear\"},{\"op\":\"import\",\"file\":\"arm.glb\"}]");
    CHECK(s.scene.joint_count == 3 && s.scene.object_count == 2); /* with the collision */
    if (s.scene.joint_count == 3) {
        CHECK(!strcmp(s.scene.joints[2].name, "elbow") && s.scene.joints[2].parent == 1);
        NEAR(s.scene.joints[2].at.x, 0, 1e-5);
        NEAR(s.scene.joints[2].at.y, 0.15, 1e-3);
        const g3d_mesh *mesh = &s.scene.objects[0].mesh;
        CHECK(s.scene.objects[0].root == 0 && mesh->skin);
        for (int v = 0; mesh->skin && v < mesh->vert_count; v++)
            if (mesh->verts[v].x > 0.99f)
                CHECK(mesh->skin[v].joint[0] == 2 && mesh->skin[v].weight[0] == 191 && mesh->skin[v].weight[1] == 64);
    }
    expect_ok(&s, "[{\"op\":\"export\",\"file\":\"parts.glb\",\"layout\":\"separate\",\"object\":\"arm\"}]");
    uint8_t *data;
    size_t size;
    CHECK(g3d_read_file("test_output/parts_collision.glb", &data, &size));
    free(data);

    /* Both sides, and one leg that never moves the other. */
    expect_ok(&s, "[{\"op\":\"clear\"},{\"op\":\"skeleton\",\"joints\":[{\"name\":\"hips\",\"at\":[0,1,0]},"
        "{\"name\":\"leg_l\",\"parent\":\"hips\",\"at\":[0.1,1,0],\"tail\":[0.1,0,0],\"mirror\":true}]},"
        "{\"op\":\"add\",\"name\":\"leg\",\"shape\":\"cylinder\",\"radius\":0.09,\"height\":0.8,\"at\":[0.1,0.4,0]},"
        "{\"op\":\"mirror\",\"object\":\"leg\"},{\"op\":\"attach\"},{\"op\":\"duplicate\",\"object\":\"leg\",\"name\":\"b\"},"
        "{\"op\":\"join\",\"object\":[\"leg\",\"b\"]}]");
    CHECK(s.scene.joint_count == 3 && s.scene.objects[0].root == 0);
    if (s.scene.joint_count == 3)
        NEAR(s.scene.joints[2].at.x, -0.1, 1e-6);
    skin = g3d_skin_object(&s.scene, &s.scene.objects[0]);
    for (int v = 0; v < s.scene.objects[0].mesh.vert_count; v++)
        for (int k = 0; k < 4; k++)
            CHECK(!skin[v].weight[k] || skin[v].joint[k] != (s.scene.objects[0].mesh.verts[v].x > 0 ? 2 : 1));
    free(skin);

    expect_error(&s, "[{\"op\":\"skeleton\",\"joints\":[{\"name\":\"x\",\"parent\":\"no\",\"at\":[0,0,0]}]}]", "parent");
    expect_error(&s, "[{\"op\":\"skeleton\",\"joints\":[{\"name\":\"x\",\"at\":[0,0,0],\"mirror\":true}]}]", "_l");
    expect_error(&s, "[{\"op\":\"skeleton\",\"joints\":[{\"name\":\"hips\",\"parent\":\"leg_l\",\"at\":[0,0,0]}]}]", "parent");
    expect_error(&s, "[{\"op\":\"skeleton\",\"joints\":[{\"name\":\"x\"}]}]", "at");
    expect_error(&s, "[{\"op\":\"attach\",\"weights\":\"knee\"}]", "knee");
    expect_error(&s, "[{\"op\":\"attach\",\"weights\":{\"hips\":-1}}]", "above 0");
    expect_error(&s, "[{\"op\":\"render\",\"pose\":{\"knee\":[0,0,0]}}]", "knee");
    expect_error(&s, "[{\"op\":\"render\",\"pose\":{\"hips\":[0,0]}}]", "degrees");
    expect_error(&s, "[{\"op\":\"skeleton\",\"joints\":[{\"name\":\"second\",\"at\":[0,0,0]}]},{\"op\":\"attach\"}]", "root");
    g3d_session_free(&s);
}

static void test_bake(void)
{
    g3d_session s = g3d_session_new("test_output", true);
    /* A flat square with the baked look of a bumpy one, seen from four sides. */
    expect_ok(&s, "[{\"op\":\"material\",\"name\":\"clay\",\"color\":\"#b07050\",\"roughness\":0.6},"
        "{\"op\":\"add\",\"name\":\"high\",\"shape\":\"plane\"},"
        "{\"op\":\"subdivide\",\"object\":\"high\",\"levels\":4,\"smooth\":false},"
        "{\"op\":\"subdivide\",\"object\":\"high\",\"levels\":2,\"smooth\":false},"
        "{\"op\":\"deform\",\"object\":\"high\",\"type\":\"roughen\",\"amount\":0.015,\"size\":0.2},"
        "{\"op\":\"shade\",\"object\":\"high\",\"angle\":180},"
        "{\"op\":\"add\",\"name\":\"low\",\"shape\":\"plane\"},"
        "{\"op\":\"assign\",\"object\":[\"high\",\"low\"],\"material\":\"clay\"},"
        "{\"op\":\"duplicate\",\"object\":\"low\",\"name\":\"flat\"},"
        "{\"op\":\"bake\",\"object\":\"low\",\"from\":\"high\",\"name\":\"baked\",\"size\":256,\"shadow\":0,\"samples\":4}]");
    const char *names[3] = { "high", "low", "flat" };
    g3d_image *images[3][4];
    uint8_t *file;
    size_t size;
    for (int side = 0; side < 4; side++)
        for (int i = 0; i < 3; i++) {
            char script[300];
            snprintf(script, sizeof script, "[{\"op\":\"render\",\"object\":\"%s\",\"file\":\"bake.png\",\"size\":128,"
                     "\"azimuth\":%d,\"elevation\":60}]", names[i], side * 90);
            expect_ok(&s, script);
            CHECK(g3d_read_file("test_output/bake.png", &file, &size));
            CHECK(g3d_image_decode(file, size, "view", &images[i][side]));
            free(file);
        }
    for (int side = 0; side < 4; side++) {
        double baked = image_difference(images[0][side], images[1][side]);
        double flat = image_difference(images[0][side], images[2][side]);
        CHECK(baked < 1.5 && baked * 3 < flat);
        for (int i = 0; i < 3; i++)
            g3d_image_release(images[i][side]);
    }
    expect_error(&s, "[{\"op\":\"bake\",\"object\":\"low\",\"from\":\"low\",\"name\":\"x\"}]", "cannot include the object itself");
    expect_error(&s, "[{\"op\":\"bake\",\"object\":\"low\",\"name\":\"x\",\"size\":500}]", "must be 64, 128");

    /* Two materials become one, wear stays on outer edges, and shadows are kept in the vertices. */
    cJSON *answer = run(&s, "[{\"op\":\"clear\"},{\"op\":\"material\",\"name\":\"a\",\"color\":\"#204080\"},"
        "{\"op\":\"material\",\"name\":\"b\",\"color\":\"#802020\"},"
        "{\"op\":\"add\",\"name\":\"box\",\"shape\":\"box\"},{\"op\":\"assign\",\"material\":\"a\"},"
        "{\"op\":\"assign\",\"material\":\"b\",\"select\":\"top\"},"
        "{\"op\":\"bake\",\"object\":\"box\",\"name\":\"one\",\"size\":128,\"wear\":0.8,\"wear_color\":\"#ffffff\",\"edge\":0.05},"
        "{\"op\":\"inspect\"},"
        "{\"op\":\"export\",\"file\":\"baked.glb\"},"
        "{\"op\":\"add\",\"name\":\"post\",\"shape\":\"box\",\"size\":[0.2,1,0.2],\"at\":[0,1,0]},"
        "{\"op\":\"shadow\"},{\"op\":\"export\",\"file\":\"shadow.glb\"}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    CHECK(result_number(answer, 7, "objects", 0, "pixels_per_metre") > 20);
    cJSON_Delete(answer);
    const g3d_image *color = NULL;
    for (int i = 0; i < s.scene.image_count; i++)
        if (!strcmp(s.scene.images[i]->name, "one_color"))
            color = s.scene.images[i];
    CHECK(color != NULL);
    if (color) {
        int blue = 0, red = 0, white = 0;
        for (int i = 0; i < 128 * 128; i++) {
            const uint8_t *p = color->pixels + 4 * i;
            blue += p[2] > 100 && p[0] < 60;
            red += p[0] > 100 && p[2] < 60;
            white += p[0] > 200 && p[2] > 200;
        }
        CHECK(blue > red && red > 1000 && white > 100 && white * 2 < blue + red);
    }
    g3d_model model = g3d_model_new(&s.scene, NULL);
    float darkest = 1, lightest = 0;
    bool tangents = true;
    for (int p = 0; p < model.part_count; p++)
        for (int i = 0; i < model.parts[p].vertex_count; i++) {
            const g3d_vertex *v = &model.parts[p].vertices[i];
            darkest = fminf(darkest, v->shade);
            lightest = fmaxf(lightest, v->shade);
            if (s.scene.materials[model.parts[p].material < 0 ? 0 : model.parts[p].material].maps[G3D_MAP_NORMAL] >= 0)
                tangents = tangents && fabsf(v->tangent[3]) == 1;
        }
    CHECK(tangents && darkest < 0.95f && lightest > 0.95f);
    g3d_model_free(&model);
    expect_ok(&s, "[{\"op\":\"shadow\",\"strength\":0.2}]");
    expect_ok(&s, "[{\"op\":\"undo\"}]");
    NEAR(s.scene.shadow, 0.7, 1e-6);
    expect_ok(&s, "[{\"op\":\"clear\"}]");
    CHECK(s.scene.shadow == 0);
    g3d_session_free(&s);
}

/* Where a point that belongs to one joint is, at a moment of a clip. */
static g3d_vec3 clip_point(const g3d_scene *scene, const char *clip, float time, const char *joint, g3d_vec3 point)
{
    g3d_pose *pose = g3d_pose_new(scene);
    g3d_matrix joints[G3D_MAX_JOINTS];
    g3d_clip_sample(&scene->clips[g3d_scene_find_clip(scene, clip)], time, pose);
    g3d_pose_matrices(scene, pose, joints);
    free(pose);
    g3d_skin whole = { { (uint8_t)g3d_scene_find_joint(scene, joint), 0, 0, 0 }, { 255, 0, 0, 0 } };
    return g3d_skin_point(joints, &whole, point);
}

static void test_animation(void)
{
    g3d_session s = g3d_session_new("test_output", true);
    const float times[4] = { 0, 1, 2, 3 }, values[4] = { 0, 1, 1, 5 };
    NEAR(g3d_curve(times, values, 4, 0, 1.5f), 1, 1e-6); /* never swings past a point */
    NEAR(g3d_curve(times, values, 4, 0, 0.5f), 0.5, 1e-6);
    NEAR(g3d_curve(times, values, 4, 0, 9), 5, 1e-6);
    g3d_quat turn = g3d_quat_from_degrees(g3d_v3(20, 130, -70));
    g3d_vec3 a = g3d_quat_rotate(turn, g3d_v3(1, 2, 3)), b = g3d_rotate(g3d_v3(1, 2, 3), g3d_v3(20, 130, -70));
    NEAR(g3d_length(g3d_sub(a, b)), 0, 1e-5);

    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"motion\":\"spin\"}]", "skeleton");
    /* Legs that lean, so that the rest pose is not a special case. */
    const char *body = "{\"op\":\"skeleton\",\"joints\":[{\"name\":\"Root\",\"at\":[0,0,0],\"bone\":false},{\"name\":\"pelvis\",\"parent\":\"Root\",\"at\":[0,1,0]},"
        "{\"name\":\"thigh_l\",\"parent\":\"pelvis\",\"at\":[0.1,0.95,0],\"mirror\":true},{\"name\":\"shin_l\",\"parent\":\"thigh_l\",\"at\":[0.1,0.55,0.06],\"mirror\":true},"
        "{\"name\":\"foot_l\",\"parent\":\"shin_l\",\"at\":[0.1,0.1,-0.02],\"tail\":[0.1,0,0.15],\"mirror\":true}]}";
    char list[1600];
    snprintf(list, sizeof list, "[{\"op\":\"add\",\"name\":\"leg\",\"shape\":\"box\",\"size\":[0.1,1,0.1],\"at\":[0.1,0.5,0]},"
        "{\"op\":\"add\",\"name\":\"shoe\",\"shape\":\"box\",\"size\":[0.1,0.1,0.25],\"at\":[0.1,0.05,0.05]},%s,{\"op\":\"attach\"},"
        "{\"op\":\"attach\",\"object\":\"shoe\",\"weights\":\"foot_l\"},{\"op\":\"animate\",\"name\":\"walk\",\"motion\":\"walk\"},"
        "{\"op\":\"animate\",\"name\":\"run\",\"motion\":\"run\",\"length\":0.6,\"stride\":1.5}]", body);
    expect_ok(&s, list);
    CHECK(s.scene.clip_count == 2);
    for (int c = 0; c < 2 && s.scene.clip_count == 2; c++) {
        const g3d_clip *clip = &s.scene.clips[c];
        CHECK(clip->loop && g3d_clip_jump(&s.scene, clip) < 1e-4f);
        /* In the middle of the time on the ground the sole is flat and moves back
           at one speed. It never goes through the floor. */
        float from = clip->length * (c ? 0.08f : 0.12f), to = clip->length * (c ? 0.16f : 0.33f), speed = c ? 2.5f : 0;
        g3d_vec3 heel = g3d_v3(0.1f, 0, -0.075f), toe = g3d_v3(0.1f, 0, 0.175f);
        g3d_vec3 first = clip_point(&s.scene, clip->name, from, "foot_l", heel), last = clip_point(&s.scene, clip->name, to, "foot_l", heel);
        if (c)
            NEAR((first.z - last.z) / (to - from), speed, 0.15);
        else
            speed = (first.z - last.z) / (to - from);
        for (int i = 0; i <= 200; i++) {
            float time = clip->length * (float)i / 200;
            g3d_vec3 h = clip_point(&s.scene, clip->name, time, "foot_l", heel), t = clip_point(&s.scene, clip->name, time, "foot_l", toe);
            CHECK(h.y > -0.004f && t.y > -0.004f);
            if (!c && time > from && time < to) {
                NEAR(h.y, 0, 0.004);
                NEAR(h.z, first.z - speed * (time - from), 0.004);
            }
        }
    }
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"motion\":\"walk\",\"stride\":9}]", "too long");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"motion\":\"walk\",\"joints\":{\"leg\":\"thigh_l\"}}]", "leg_l");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"motion\":\"walk\",\"angle\":9}]", "only for");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\"}]", "keys");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"motion\":\"open\"}]", "hinge");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"keys\":[{\"time\":0,\"pose\":{\"tail\":[0,0,0]}}]}]", "length");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"keys\":[{\"time\":1,\"pose\":{\"tail\":[0,0,0]}}]}]", "no joint");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"keys\":[{\"time\":1,\"pose\":{\"Root\":[0,0]}}]}]", "degrees");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"keys\":[{\"time\":1,\"bend\":{}}]}]", "pose");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"length\":5,\"keys\":[{\"time\":1,\"move\":{\"Root\":[0,0,0]}},{\"time\":0.5}]}]", "order");
    expect_error(&s, "[{\"op\":\"animate\",\"name\":\"x\",\"keys\":[{\"time\":1,\"scale\":{\"Root\":0}}]}]", "above 0");
    expect_error(&s, "[{\"op\":\"render\",\"clip\":\"swim\"}]", "walk");
    expect_error(&s, "[{\"op\":\"render\",\"time\":1}]", "clip");
    expect_error(&s, "[{\"op\":\"export\",\"file\":\"x.glb\",\"clips\":\"swim\"}]", "walk");

    /* Keys: the values at their times, whole turns, and loops that close. */
    expect_ok(&s, "[{\"op\":\"animate\",\"name\":\"own\",\"length\":2,\"loop\":true,\"keys\":["
        "{\"time\":0.5,\"pose\":{\"thigh_l\":[-30,0,0]},\"move\":{\"pelvis\":[0,0.1,0]}},{\"time\":1,\"pose\":{\"thigh_l\":[50,0,0]},\"scale\":{\"pelvis\":2}}]},"
        "{\"op\":\"animate\",\"name\":\"turn\",\"blend\":\"linear\",\"keys\":[{\"time\":0,\"pose\":{\"Root\":[0,0,0]}},{\"time\":1,\"pose\":{\"Root\":[0,360,0]}}]},"
        "{\"op\":\"animate\",\"name\":\"spin\",\"motion\":\"spin\",\"angle\":-720},{\"op\":\"animate\",\"name\":\"bob\",\"motion\":\"bob\",\"amount\":0.2},"
        "{\"op\":\"animate\",\"name\":\"open\",\"motion\":\"open\",\"joint\":\"foot_l\",\"angle\":90,\"length\":1}]");
    const g3d_clip *own = &s.scene.clips[g3d_scene_find_clip(&s.scene, "own")];
    CHECK(g3d_clip_jump(&s.scene, own) < 1e-4f);
    g3d_pose *pose = g3d_pose_new(&s.scene);
    int thigh = g3d_scene_find_joint(&s.scene, "thigh_l"), pelvis = g3d_scene_find_joint(&s.scene, "pelvis");
    g3d_clip_sample(own, 0.5f, pose);
    NEAR(g3d_quat_angle(pose[thigh].turn, g3d_quat_from_degrees(g3d_v3(-30, 0, 0))), 0, 0.1);
    NEAR(pose[pelvis].move.y, 0.1, 1e-5);
    NEAR(pose[pelvis].scale.y, 2, 1e-5);
    g3d_clip_sample(own, 1, pose);
    NEAR(g3d_quat_angle(pose[thigh].turn, g3d_quat_from_degrees(g3d_v3(50, 0, 0))), 0, 0.1);
    free(pose);
    g3d_vec3 half = clip_point(&s.scene, "turn", 0.25f, "Root", g3d_v3(1, 0, 0)); /* a quarter turn to the left */
    NEAR(half.z, -1, 1e-3);
    half = clip_point(&s.scene, "spin", 0.25f, "Root", g3d_v3(1, 0, 0));
    NEAR(half.z, 1, 1e-3);
    half = clip_point(&s.scene, "bob", 0.5f, "Root", g3d_v3(0, 0, 0));
    NEAR(half.y, 0.2, 1e-3);

    /* The file gives the same motion back, from fewer keys. */
    g3d_scene before = g3d_scene_clone(&s.scene);
    cJSON *answer = run(&s, "[{\"op\":\"render\",\"clip\":\"walk\",\"size\":64,\"view\":[\"front\",\"left\"]},{\"op\":\"render\",\"clip\":\"own\",\"time\":0.3,\"size\":64},"
        "{\"op\":\"export\",\"file\":\"walk.glb\",\"clips\":[\"walk\",\"own\",\"open\"]},{\"op\":\"export\",\"file\":\"walk2.glb\",\"layout\":\"godot\"},"
        "{\"op\":\"clear\"},{\"op\":\"import\",\"file\":\"walk2.glb\"},{\"op\":\"inspect\"},{\"op\":\"clear\"},{\"op\":\"import\",\"file\":\"walk.glb\"}]");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(answer, "ok")));
    cJSON_Delete(answer);
    CHECK(s.scene.clip_count == 3 && s.scene.joint_count == before.joint_count);
    static const char *const clips[3] = { "walk", "own", "open" };
    for (int c = 0; c < 3 && s.scene.clip_count == 3; c++) {
        int was = g3d_scene_find_clip(&before, clips[c]), is = g3d_scene_find_clip(&s.scene, clips[c]);
        CHECK(is >= 0);
        if (is < 0)
            continue;
        CHECK(s.scene.clips[is].loop == before.clips[was].loop);
        NEAR(s.scene.clips[is].length, before.clips[was].length, 1e-4);
        int keys[2] = { 0, 0 };
        for (int k = 0; k < before.clips[was].track_count; k++)
            keys[0] += before.clips[was].tracks[k].count;
        for (int k = 0; k < s.scene.clips[is].track_count; k++)
            keys[1] += s.scene.clips[is].tracks[k].count;
        CHECK(c || keys[1] < keys[0]);
        for (int i = 0; i <= 40; i++) {
            float time = before.clips[was].length * (float)i / 40;
            g3d_vec3 one = clip_point(&before, clips[c], time, "foot_l", g3d_v3(0.1f, 0, 0.1f));
            g3d_vec3 two = clip_point(&s.scene, clips[c], time, "foot_l", g3d_v3(0.1f, 0, 0.1f));
            NEAR(g3d_length(g3d_sub(one, two)), 0, 0.006);
        }
    }
    g3d_scene_free(&before);
    g3d_session_free(&s);
}

int main(void)
{
    test_shapes();
    test_edits();
    test_uv();
    test_textures();
    test_hull();
    test_commands();
    test_export();
    test_compression();
    test_quality();
    test_bake();
    test_boolean();
    test_cards();
    test_skeleton();
    test_animation();
    if (!failures)
        puts("all checks passed");
    return failures != 0;
}
