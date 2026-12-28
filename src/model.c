#include "model.h"

#include "bake.h"
#include "cards.h"
#include "meshoptimizer.h"
#include "mikktspace.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

g3d_model g3d_model_new(g3d_scene *scene, const bool *use)
{
    g3d_model model = { g3d_alloc((size_t)scene->material_count + 1, sizeof *model.parts), 0 };
    for (int material = -1; material < scene->material_count; material++) {
        int triangles = 0;
        for (int o = 0; o < scene->object_count; o++) {
            const g3d_mesh *mesh = &scene->objects[o].mesh;
            for (int f = 0; (!use || use[o]) && f < mesh->face_count; f++)
                if (mesh->faces[f].material == material)
                    triangles += mesh->faces[f].count - 2;
        }
        if (!triangles)
            continue;
        g3d_part *part = &model.parts[model.part_count++];
        part->material = material;
        part->vertices = g3d_alloc((size_t)triangles * 3, sizeof *part->vertices);
        part->indices = g3d_alloc((size_t)triangles * 3, sizeof *part->indices);
        part->flags = g3d_alloc((size_t)triangles, 1);
    }
    int *part_of = g3d_alloc((size_t)scene->material_count + 1, sizeof *part_of);
    for (int i = 0; i < model.part_count; i++)
        part_of[model.parts[i].material + 1] = i;
    for (int o = 0; o < scene->object_count; o++) {
        g3d_mesh *mesh = &scene->objects[o].mesh;
        if (use && !use[o])
            continue;
        g3d_mesh_update_uv(mesh, scene->strips);
        g3d_skin *skin = scene->objects[o].root >= 0 ? g3d_skin_object(scene, &scene->objects[o]) : NULL;
        g3d_vec3 *normals = g3d_mesh_normals(mesh), center, half;
        bool crown = g3d_mesh_crown(mesh, &center, &half);
        for (int f = 0; f < mesh->face_count; f++) {
            const g3d_face *face = &mesh->faces[f];
            g3d_part *part = &model.parts[part_of[face->material + 1]];
            int count = face->count - 2;
            int *corners = g3d_alloc((size_t)count * 3, sizeof *corners);
            g3d_face_triangulate(mesh, f, corners);
            for (int t = 0; t < count; t++) {
                uint8_t flags = face->selected ? G3D_TRI_SELECTED : 0;
                for (int i = 0; i < 3; i++) {
                    int a = corners[3 * t + i], b = corners[3 * t + (i + 1) % 3];
                    if ((a + 1) % face->count == b)
                        flags |= (uint8_t)(1 << i);
                    int c = face->first + a;
                    g3d_vertex vertex = { mesh->verts[mesh->corners[c].vertex], normals[c], mesh->corners[c].uv,
                                          { 0, 0, 0, 0 }, 1, { { 0 }, { 0 } } };
                    if (skin)
                        vertex.skin = skin[mesh->corners[c].vertex];
                    if (crown && face->card == G3D_CARD_ROUND) {
                        /* Little light reaches the inside of a tree. */
                        g3d_vec3 d = g3d_sub(vertex.position, center);
                        float out = g3d_length(g3d_v3(d.x / half.x, d.y / half.y, d.z / half.z));
                        vertex.shade = 0.4f + 0.6f * g3d_clamp((out - 0.25f) / 0.6f, 0, 1);
                    }
                    part->indices[part->index_count++] = (unsigned)part->vertex_count;
                    part->vertices[part->vertex_count++] = vertex;
                }
                part->flags[part->index_count / 3 - 1] = flags;
            }
            free(corners);
        }
        free(normals);
        free(skin);
    }
    free(part_of);
    for (int i = 0; i < model.part_count; i++) {
        int material = model.parts[i].material;
        if (material >= 0 && scene->materials[material].maps[G3D_MAP_NORMAL] >= 0)
            g3d_part_tangents(&model.parts[i]);
    }
    if (scene->shadow > 0)
        g3d_shade_vertices(scene, &model, scene->shadow, scene->shadow_reach);
    return model;
}

static g3d_vertex *tangent_vertex(const SMikkTSpaceContext *context, int face, int corner)
{
    g3d_part *part = context->m_pUserData;
    return &part->vertices[part->indices[3 * face + corner]];
}

static int tangent_faces(const SMikkTSpaceContext *context)
{
    return ((const g3d_part *)context->m_pUserData)->index_count / 3;
}

static int tangent_corners(const SMikkTSpaceContext *context, int face)
{
    (void)context, (void)face;
    return 3;
}

static void tangent_position(const SMikkTSpaceContext *context, float *out, int face, int corner)
{
    memcpy(out, &tangent_vertex(context, face, corner)->position, 3 * sizeof *out);
}

static void tangent_normal(const SMikkTSpaceContext *context, float *out, int face, int corner)
{
    memcpy(out, &tangent_vertex(context, face, corner)->normal, 3 * sizeof *out);
}

static void tangent_uv(const SMikkTSpaceContext *context, float *out, int face, int corner)
{
    memcpy(out, &tangent_vertex(context, face, corner)->uv, 2 * sizeof *out);
}

static void tangent_store(const SMikkTSpaceContext *context, const float *tangent, float sign, int face, int corner)
{
    float *out = tangent_vertex(context, face, corner)->tangent;
    memcpy(out, tangent, 3 * sizeof *out);
    out[3] = -sign; /* V grows downwards in glTF */
}

void g3d_part_tangents(g3d_part *part)
{
    SMikkTSpaceInterface calls = { .m_getNumFaces = tangent_faces, .m_getNumVerticesOfFace = tangent_corners,
                                   .m_getPosition = tangent_position, .m_getNormal = tangent_normal,
                                   .m_getTexCoord = tangent_uv, .m_setTSpaceBasic = tangent_store };
    SMikkTSpaceContext context = { &calls, part };
    genTangSpaceDefault(&context);
}

void g3d_model_free(g3d_model *model)
{
    for (int i = 0; i < model->part_count; i++) {
        free(model->parts[i].vertices);
        free(model->parts[i].indices);
        free(model->parts[i].flags);
    }
    free(model->parts);
    memset(model, 0, sizeof *model);
}

int g3d_model_triangles(const g3d_model *model)
{
    int sum = 0;
    for (int i = 0; i < model->part_count; i++)
        sum += model->parts[i].index_count / 3;
    return sum;
}

int g3d_model_vertices(const g3d_model *model)
{
    int sum = 0;
    for (int i = 0; i < model->part_count; i++)
        sum += model->parts[i].vertex_count;
    return sum;
}

g3d_bounds g3d_model_bounds(const g3d_model *model)
{
    g3d_bounds bounds = g3d_bounds_empty();
    for (int i = 0; i < model->part_count; i++)
        for (int v = 0; v < model->parts[i].vertex_count; v++)
            g3d_bounds_add(&bounds, model->parts[i].vertices[v].position);
    return bounds;
}

static void share_vertices(g3d_part *part)
{
    size_t indices = (size_t)part->index_count, vertices = (size_t)part->vertex_count;
    unsigned *remap = g3d_alloc(vertices, sizeof *remap);
    size_t unique = meshopt_generateVertexRemap(remap, part->indices, indices, part->vertices, vertices,
                                                sizeof *part->vertices);
    meshopt_remapIndexBuffer(part->indices, part->indices, indices, remap);
    meshopt_remapVertexBuffer(part->vertices, part->vertices, vertices, sizeof *part->vertices, remap);
    part->vertex_count = (int)unique;
    free(remap);
}

void g3d_model_optimize(g3d_model *model)
{
    int kept = 0;
    for (int i = 0; i < model->part_count; i++) {
        g3d_part part = model->parts[i];
        free(part.flags);
        part.flags = NULL;
        share_vertices(&part);
        /* Triangles without any area cost work and show nothing. */
        int used = 0;
        for (int t = 0; t < part.index_count; t += 3) {
            const unsigned *tri = part.indices + t;
            g3d_vec3 a = part.vertices[tri[0]].position;
            g3d_vec3 area = g3d_cross(g3d_sub(part.vertices[tri[1]].position, a),
                                      g3d_sub(part.vertices[tri[2]].position, a));
            if (g3d_dot(area, area) <= 0)
                continue;
            memmove(part.indices + used, tri, 3 * sizeof *tri);
            used += 3;
        }
        part.index_count = used;
        if (!used) {
            free(part.vertices);
            free(part.indices);
            continue;
        }
        meshopt_optimizeVertexCache(part.indices, part.indices, (size_t)used, (size_t)part.vertex_count);
        part.vertex_count = (int)meshopt_optimizeVertexFetch(part.vertices, part.indices, (size_t)used, part.vertices,
                                                             (size_t)part.vertex_count, sizeof *part.vertices);
        model->parts[kept++] = part;
    }
    model->part_count = kept;
}

static bool textured(const g3d_scene *scene, int material)
{
    for (int i = 0; material >= 0 && i < G3D_MAP_COUNT; i++)
        if (scene->materials[material].maps[i] >= 0)
            return true;
    return false;
}

typedef struct { const g3d_vertex *vertices; const int *part; } seam_context;

static int same_wedge(void *context, unsigned a, unsigned b)
{
    const seam_context *c = context;
    return c->part[a] == c->part[b] && c->vertices[a].uv.x == c->vertices[b].uv.x &&
           c->vertices[a].uv.y == c->vertices[b].uv.y;
}

/* Lets small loose pieces disappear at a distance. Without a limit on the
   change, that could remove the whole model. */
static unsigned prune(float max_error) { return max_error < 0.5f ? meshopt_SimplifyPrune : 0; }

/* Where each vertex goes in two poses with every joint bent. Simplifying keeps
   these as well as the shape at rest, so rows of vertices that a limb needs to
   bend stay, though they look useless while it is straight. */
enum { BEND = 6 };
static void bend_test(const g3d_scene *scene, g3d_vec3 p, const g3d_skin *skin, const g3d_matrix *poses, float out[BEND])
{
    for (int i = 0; i < 2; i++) {
        g3d_vec3 to = g3d_skin_point(poses + i * scene->joint_count, skin, p);
        memcpy(out + 3 * i, &to, sizeof to);
    }
}

static g3d_matrix *bend_poses(const g3d_scene *scene)
{
    g3d_pose *pose = g3d_pose_new(scene);
    g3d_matrix *poses = g3d_alloc((size_t)scene->joint_count * 2, sizeof *poses);
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < scene->joint_count; j++)
            pose[j].turn = g3d_quat_from_degrees(i ? g3d_v3(0, 0, 35) : g3d_v3(35, 0, 0));
        g3d_pose_matrices(scene, pose, poses + i * scene->joint_count);
    }
    free(pose);
    return poses;
}

static g3d_model simplify_model(const g3d_model *model, const g3d_scene *scene, int triangles, float max_error,
                             float *error)
{
    /* All parts go through together, so no cracks open between materials. */
    int vertex_total = g3d_model_vertices(model), index_total = 3 * g3d_model_triangles(model);
    g3d_vertex *vertices = g3d_alloc((size_t)vertex_total, sizeof *vertices);
    unsigned *indices = g3d_alloc((size_t)index_total, sizeof *indices);
    unsigned *result = g3d_alloc((size_t)index_total, sizeof *result);
    int *part_of = g3d_alloc((size_t)vertex_total, sizeof *part_of);
    int vertex_count = 0, index_count = 0;
    for (int i = 0; i < model->part_count; i++) {
        const g3d_part *part = &model->parts[i];
        for (int k = 0; k < part->index_count; k++)
            indices[index_count++] = part->indices[k] + (unsigned)vertex_count;
        for (int v = 0; v < part->vertex_count; v++) {
            part_of[vertex_count] = i;
            vertices[vertex_count++] = part->vertices[v];
        }
    }

    /* Hard edges may be softened, but not borders between materials or
       between separate pieces of a texture. */
    unsigned *by_position = g3d_alloc((size_t)vertex_count, sizeof *by_position);
    unsigned *by_wedge = g3d_alloc((size_t)vertex_count, sizeof *by_wedge);
    unsigned char *lock = g3d_alloc((size_t)vertex_count, 1);
    seam_context context = { vertices, part_of };
    size_t positions = meshopt_generateVertexRemapCustom(by_position, NULL, (size_t)vertex_count, &vertices->position.x,
                                                         (size_t)vertex_count, sizeof *vertices, NULL, NULL);
    meshopt_generateVertexRemapCustom(by_wedge, NULL, (size_t)vertex_count, &vertices->position.x,
                                      (size_t)vertex_count, sizeof *vertices, same_wedge, &context);
    int *wedge = g3d_alloc(positions, sizeof *wedge);
    int *part_at = g3d_alloc(positions, sizeof *part_at);
    for (int pass = 0; pass < 2; pass++)
        for (int v = 0; v < vertex_count; v++) {
            unsigned p = by_position[v];
            bool split = false;
            if (!pass) {
                if (!wedge[p]) {
                    wedge[p] = (int)by_wedge[v] + 1;
                    part_at[p] = part_of[v] + 1;
                } else {
                    if (part_at[p] != part_of[v] + 1)
                        part_at[p] = -1;
                    if (wedge[p] != (int)by_wedge[v] + 1)
                        wedge[p] = -1;
                }
                continue;
            }
            split = part_at[p] < 0 || (wedge[p] < 0 && textured(scene, model->parts[part_of[v]].material));
            lock[v] = split ? meshopt_SimplifyVertex_Protect : 0;
        }

    /* Normals, then the bent poses in units of the model's size. */
    g3d_bounds bounds = g3d_model_bounds(model);
    float bend = 0.7f / (g3d_length(g3d_sub(bounds.max, bounds.min)) + 1e-9f), weights[3 + BEND] = { 0.5f, 0.5f, 0.5f };
    float (*extra)[3 + BEND] = g3d_alloc((size_t)vertex_count, sizeof *extra);
    bool skinned = false;
    g3d_matrix *poses = bend_poses(scene);
    for (int i = 0; i < BEND; i++)
        weights[3 + i] = bend;
    for (int v = 0; v < vertex_count; v++) {
        memcpy(extra[v], &vertices[v].normal, sizeof vertices[v].normal);
        bend_test(scene, vertices[v].position, &vertices[v].skin, poses, extra[v] + 3);
        skinned = skinned || vertices[v].skin.weight[0];
    }
    free(poses);
    float reached = 0;
    size_t left = meshopt_simplifyWithAttributes(
        result, indices, (size_t)index_count, &vertices->position.x, (size_t)vertex_count, sizeof *vertices,
        extra[0], sizeof *extra, weights, skinned ? 3 + BEND : 3, lock, (size_t)triangles * 3, max_error,
        meshopt_SimplifyPermissive | prune(max_error), &reached);
    free(extra);
    if (error)
        *error = reached;

    g3d_model out = { g3d_alloc((size_t)model->part_count, sizeof *out.parts), model->part_count };
    int *first = g3d_alloc((size_t)model->part_count, sizeof *first);
    for (int i = 0, base = 0; i < model->part_count; base += model->parts[i++].vertex_count) {
        const g3d_part *part = &model->parts[i];
        first[i] = base;
        out.parts[i].material = part->material;
        out.parts[i].vertices = g3d_copy(part->vertices, (size_t)part->vertex_count, sizeof *part->vertices);
        out.parts[i].vertex_count = part->vertex_count;
        out.parts[i].indices = g3d_alloc(left, sizeof *out.parts[i].indices);
    }
    for (size_t t = 0; t + 2 < left; t += 3) {
        int p = part_of[result[t]];
        if (part_of[result[t + 1]] != p || part_of[result[t + 2]] != p)
            continue; /* cannot happen while material borders are protected */
        for (size_t k = 0; k < 3; k++)
            out.parts[p].indices[out.parts[p].index_count++] = result[t + k] - (unsigned)first[p];
    }
    free(first);
    free(part_at);
    free(wedge);
    free(lock);
    free(by_wedge);
    free(by_position);
    free(part_of);
    free(result);
    free(indices);
    free(vertices);
    return out;
}

/* Whether a point lies above or below a face. */
static bool covers(const g3d_mesh *mesh, int f, g3d_vec3 normal, g3d_vec3 p)
{
    const g3d_corner *corners = mesh->corners + mesh->faces[f].first;
    int count = mesh->faces[f].count;
    float ax = fabsf(normal.x), ay = fabsf(normal.y), az = fabsf(normal.z);
    int u = ax > ay && ax > az ? 1 : 0, v = az >= ax && az >= ay ? 1 : 2;
    bool inside = false;
    for (int i = 0, j = count - 1; i < count; j = i++) {
        g3d_vec3 a = mesh->verts[corners[i].vertex], b = mesh->verts[corners[j].vertex];
        float av = g3d_axis(a, v), bv = g3d_axis(b, v), pv = g3d_axis(p, v);
        if ((av > pv) != (bv > pv) &&
            g3d_axis(p, u) < (g3d_axis(b, u) - g3d_axis(a, u)) * (pv - av) / (bv - av) + g3d_axis(a, u))
            inside = !inside;
    }
    return inside;
}

/* The face of `mesh` that best stands for a new triangle: near, and turned the
   same way. */
static int source_face(const g3d_mesh *mesh, const g3d_vec3 *centers, const g3d_vec3 *normals, g3d_vec3 center,
                       g3d_vec3 normal)
{
    int best = 0;
    float best_score = FLT_MAX;
    for (int f = 0; f < mesh->face_count; f++) {
        g3d_vec3 offset = g3d_sub(center, centers[f]);
        /* Large faces with cuts can lie right below a point far from their centre. */
        if (covers(mesh, f, normals[f], center))
            offset = g3d_mul(normals[f], g3d_dot(offset, normals[f]));
        float turn = 1 - g3d_dot(normals[f], normal);
        float score = g3d_dot(offset, offset) * (1 + 8 * turn * turn);
        if (turn < 1 && score < best_score) {
            best_score = score;
            best = f;
        }
    }
    return best;
}

/* Continues a face's texture to a point near it. */
static g3d_vec2 extend_uv(const g3d_mesh *mesh, const g3d_face *face, g3d_vec3 normal, g3d_vec3 p)
{
    /* The widest triangle of the face describes its mapping best. */
    const g3d_corner *c = mesh->corners + face->first;
    g3d_vec3 a = mesh->verts[c[0].vertex], e1 = { 0, 0, 0 }, e2 = { 0, 0, 0 };
    float widest = 0;
    int second = 1, third = 2;
    for (int i = 1; i + 1 < face->count; i++)
        for (int j = i + 1; j < face->count; j++) {
            g3d_vec3 u = g3d_sub(mesh->verts[c[i].vertex], a), v = g3d_sub(mesh->verts[c[j].vertex], a);
            float area = fabsf(g3d_dot(normal, g3d_cross(u, v)));
            if (area > widest)
                widest = area, e1 = u, e2 = v, second = i, third = j;
        }
    if (widest <= 1e-14f)
        return c[0].uv;
    g3d_vec3 d = g3d_sub(p, a);
    float area = g3d_dot(normal, g3d_cross(e1, e2));
    float s = g3d_dot(normal, g3d_cross(d, e2)) / area, t = g3d_dot(normal, g3d_cross(e1, d)) / area;
    return g3d_v2(c[0].uv.x + s * (c[second].uv.x - c[0].uv.x) + t * (c[third].uv.x - c[0].uv.x),
                  c[0].uv.y + s * (c[second].uv.y - c[0].uv.y) + t * (c[third].uv.y - c[0].uv.y));
}

/* Simplifies the bare shape, then puts materials and textures back on it. That
   keeps textures straight where simplifying finished triangles would tear or
   smear them at every seam. */
static g3d_mesh reduce_mesh(const g3d_scene *scene, g3d_object *object, float share, float max_error, float size, float *error)
{
    g3d_mesh *mesh = &object->mesh;
    const g3d_strip *strips = scene->strips;
    g3d_mesh_update_uv(mesh, strips);
    int count = 3 * g3d_mesh_triangles(mesh), used = 0;
    unsigned *indices = g3d_alloc((size_t)count, sizeof *indices), *result = g3d_alloc((size_t)count, sizeof *result);
    int *corners = g3d_alloc((size_t)count, sizeof *corners);
    unsigned char *lock = g3d_alloc((size_t)mesh->vert_count, 1);
    int *owner = g3d_alloc((size_t)mesh->vert_count, sizeof *owner);
    g3d_vec3 *centers = g3d_alloc((size_t)mesh->face_count, sizeof *centers);
    g3d_vec3 *normals = g3d_alloc((size_t)mesh->face_count, sizeof *normals);
    for (int f = 0; f < mesh->face_count; f++) {
        const g3d_face *face = &mesh->faces[f];
        centers[f] = g3d_face_center(mesh, f);
        normals[f] = g3d_face_normal(mesh, f);
        g3d_face_triangulate(mesh, f, corners);
        for (int i = 0; i < 3 * (face->count - 2); i++)
            indices[used++] = (unsigned)mesh->corners[face->first + corners[i]].vertex;
        for (int i = 0; i < face->count; i++) {
            int v = mesh->corners[face->first + i].vertex;
            const g3d_face *other = owner[v] ? &mesh->faces[owner[v] - 1] : face;
            if (other->material != face->material || other->strip != face->strip)
                lock[v] = meshopt_SimplifyVertex_Priority; /* where materials meet */
            owner[v] = f + 1;
        }
    }
    float reached = 0, weights[BEND], *extra = NULL;
    if (mesh->skin) {
        g3d_matrix *poses = bend_poses(scene);
        extra = g3d_alloc((size_t)mesh->vert_count, BEND * sizeof *extra);
        for (int v = 0; v < mesh->vert_count; v++)
            bend_test(scene, mesh->verts[v], &mesh->skin[v], poses, extra + BEND * (size_t)v);
        for (int i = 0; i < BEND; i++)
            weights[i] = 0.7f / (size + 1e-9f);
        free(poses);
    }
    size_t target = (size_t)((float)count / 3 * share) * 3;
    size_t left = meshopt_simplifyWithAttributes(result, indices, (size_t)count, &mesh->verts->x, (size_t)mesh->vert_count,
                                                 sizeof *mesh->verts, extra, extra ? BEND * sizeof *extra : 0,
                                                 extra ? weights : NULL, extra ? BEND : 0, lock, target, max_error * size,
                                                 meshopt_SimplifyErrorAbsolute | prune(max_error), &reached);
    free(extra);
    *error = fmaxf(*error, reached);

    g3d_mesh out = g3d_mesh_new();
    for (int v = 0; v < mesh->vert_count; v++)
        g3d_mesh_vertex(&out, mesh->verts[v]);
    if (mesh->skin) {
        g3d_mesh_need_skin(&out);
        memcpy(out.skin, mesh->skin, (size_t)mesh->vert_count * sizeof *out.skin);
    }
    for (size_t t = 0; t + 2 < left; t += 3) {
        int tri[3] = { (int)result[t], (int)result[t + 1], (int)result[t + 2] };
        int f = g3d_mesh_face(&out, tri, 3, NULL);
        if (f < 0)
            continue;
        int from = source_face(mesh, centers, normals, g3d_face_center(&out, f), g3d_face_normal(&out, f));
        const g3d_face *source = &mesh->faces[from];
        const g3d_strip *strip = source->strip >= 0 ? &strips[source->strip] : NULL;
        out.faces[f].material = source->material;
        for (int i = 0; i < 3; i++) {
            g3d_corner *corner = &out.corners[out.faces[f].first + i];
            corner->uv = extend_uv(mesh, source, normals[from], out.verts[corner->vertex]);
            if (strip)
                corner->uv.y = g3d_clamp(corner->uv.y, strip->top, strip->bottom);
        }
    }
    g3d_mesh_remove_unused(&out);
    /* Fewer faces meet at wider angles, so round shapes need a higher limit. */
    out.smooth_angle = fminf(mesh->smooth_angle * 1.6f, 180);
    out.uv_method = G3D_UV_IMPORTED;
    out.uv_valid = true;
    free(normals);
    free(centers);
    free(owner);
    free(lock);
    free(corners);
    free(result);
    free(indices);
    return out;
}

/* Adds the parts of `from`, sharing draw calls where the material is the same. */
static void add_model(g3d_model *to, g3d_model *from)
{
    g3d_part *parts = g3d_alloc((size_t)(to->part_count + from->part_count) + 1, sizeof *parts);
    for (int i = 0; i < to->part_count; i++)
        parts[i] = to->parts[i];
    free(to->parts);
    to->parts = parts;
    for (int i = 0; i < from->part_count; i++) {
        g3d_part *b = &from->parts[i], *a = NULL;
        for (int k = 0; k < to->part_count && !a; k++)
            a = to->parts[k].material == b->material ? &to->parts[k] : NULL;
        if (!a) {
            to->parts[to->part_count++] = *b;
            memset(b, 0, sizeof *b);
            continue;
        }
        g3d_vertex *vertices = g3d_alloc((size_t)(a->vertex_count + b->vertex_count), sizeof *vertices);
        unsigned *indices = g3d_alloc((size_t)(a->index_count + b->index_count), sizeof *indices);
        memcpy(vertices, a->vertices, (size_t)a->vertex_count * sizeof *vertices);
        memcpy(vertices + a->vertex_count, b->vertices, (size_t)b->vertex_count * sizeof *vertices);
        memcpy(indices, a->indices, (size_t)a->index_count * sizeof *indices);
        for (int k = 0; k < b->index_count; k++)
            indices[a->index_count + k] = b->indices[k] + (unsigned)a->vertex_count;
        free(a->vertices);
        free(a->indices);
        a->vertices = vertices;
        a->indices = indices;
        a->vertex_count += b->vertex_count;
        a->index_count += b->index_count;
    }
    g3d_model_free(from);
}

/* Fewer leaves, each a little larger, look better than leaves with fewer
   corners, so cards are thinned out and the solid shape is simplified. */
static g3d_model reduced(g3d_scene *scene, const bool *use, int triangles, float max_error, float *error);

static g3d_model reduced_with_cards(g3d_scene *scene, const bool *use, int triangles, float max_error, float *error)
{
    g3d_scene solid = g3d_scene_clone(scene), cards = g3d_scene_clone(scene);
    int total = 0, left = 0;
    for (int o = 0; o < scene->object_count; o++)
        total += !use || use[o] ? g3d_mesh_triangles(&scene->objects[o].mesh) : 0;
    float share = g3d_clamp((float)triangles / (float)(total ? total : 1), 0, 1);
    for (int o = 0; o < scene->object_count; o++) {
        g3d_mesh_update_uv(&solid.objects[o].mesh, solid.strips);
        g3d_mesh_free(&cards.objects[o].mesh);
        g3d_take_cards(&solid.objects[o].mesh, share, &cards.objects[o].mesh);
        cards.objects[o].mesh.uv_valid = true;
        solid.objects[o].mesh.uv_valid = solid.objects[o].mesh.uv_method == G3D_UV_IMPORTED;
        left += !use || use[o] ? g3d_mesh_triangles(&solid.objects[o].mesh) : 0;
    }
    g3d_model model = { NULL, 0 }, leaves = g3d_model_new(&cards, use);
    if (left)
        model = reduced(&solid, use, (int)((float)left * share), max_error, error);
    else if (error)
        *error = 0;
    g3d_model_optimize(&leaves);
    add_model(&model, &leaves);
    g3d_scene_free(&solid);
    g3d_scene_free(&cards);
    return model;
}

static g3d_model reduced(g3d_scene *scene, const bool *use, int triangles, float max_error, float *error)
{
    for (int o = 0; o < scene->object_count; o++)
        if ((!use || use[o]) && g3d_mesh_has_cards(&scene->objects[o].mesh))
            return reduced_with_cards(scene, use, triangles, max_error, error);
    /* A texture painted for one model has to keep its own seams. */
    bool painted = false;
    int total = 0;
    g3d_bounds bounds = g3d_bounds_empty();
    for (int o = 0; o < scene->object_count; o++) {
        const g3d_mesh *mesh = &scene->objects[o].mesh;
        if (use && !use[o])
            continue;
        total += g3d_mesh_triangles(mesh);
        for (int v = 0; v < mesh->vert_count; v++)
            g3d_bounds_add(&bounds, mesh->verts[v]);
        for (int f = 0; f < mesh->face_count && !painted; f++)
            painted = mesh->uv_method == G3D_UV_IMPORTED && textured(scene, mesh->faces[f].material);
    }
    if (painted) {
        g3d_model full = g3d_model_new(scene, use);
        g3d_model_optimize(&full);
        g3d_model small = simplify_model(&full, scene, triangles, max_error, error);
        g3d_model_free(&full);
        g3d_model_optimize(&small);
        return small;
    }
    float size = total ? g3d_length(g3d_sub(bounds.max, bounds.min)) : 1, reached = 0;
    g3d_model model = { 0 };
    for (int attempt = 0; attempt < 6; attempt++) {
        /* Each piece rounds up a little, so aim lower until the sum fits. */
        float share = (float)triangles / (float)(total ? total : 1) * (1 - 0.1f * (float)attempt);
        g3d_scene copy = g3d_scene_clone(scene);
        reached = 0;
        for (int o = 0; o < scene->object_count; o++) {
            if (use && !use[o])
                continue;
            g3d_mesh small = reduce_mesh(&copy, &copy.objects[o], share, max_error, size, &reached);
            g3d_mesh_free(&copy.objects[o].mesh);
            copy.objects[o].mesh = small;
        }
        g3d_model_free(&model);
        model = g3d_model_new(&copy, use);
        g3d_model_optimize(&model);
        g3d_scene_free(&copy);
        if (g3d_model_triangles(&model) <= triangles || reached >= 0.9f * max_error * size)
            break;
    }
    if (error)
        *error = reached / (size > 0 ? size : 1);
    return model;
}

g3d_model g3d_model_reduced(g3d_scene *scene, const bool *use, int triangles, float max_error, float *error)
{
    bool attached = false;
    for (int o = 0; o < scene->object_count; o++)
        attached = attached || ((!use || use[o]) && scene->objects[o].root >= 0);
    if (!attached)
        return reduced(scene, use, triangles, max_error, error);
    /* Every version uses the weights of the full shape, or they would bend
       differently and jump when one replaces another. */
    g3d_scene fixed = g3d_scene_clone(scene);
    for (int o = 0; o < fixed.object_count; o++) {
        g3d_object *object = &fixed.objects[o];
        if ((use && !use[o]) || object->root < 0)
            continue;
        g3d_skin *skin = g3d_skin_object(&fixed, object);
        g3d_mesh_need_skin(&object->mesh);
        memcpy(object->mesh.skin, skin, (size_t)object->mesh.vert_count * sizeof *skin);
        free(skin);
    }
    g3d_model model = reduced(&fixed, use, triangles, max_error, error);
    g3d_scene_free(&fixed);
    return model;
}

g3d_model g3d_model_clone(const g3d_model *model)
{
    g3d_model copy = { g3d_copy(model->parts, (size_t)model->part_count, sizeof *model->parts), model->part_count };
    for (int p = 0; p < copy.part_count; p++) {
        g3d_part *part = &copy.parts[p];
        part->vertices = g3d_copy(part->vertices, (size_t)part->vertex_count, sizeof *part->vertices);
        part->indices = g3d_copy(part->indices, (size_t)part->index_count, sizeof *part->indices);
        if (part->flags)
            part->flags = g3d_copy(part->flags, (size_t)part->index_count / 3, sizeof *part->flags);
    }
    return copy;
}

void g3d_model_pose(g3d_model *model, const g3d_matrix *joints)
{
    for (int p = 0; p < model->part_count; p++)
        for (int i = 0; i < model->parts[p].vertex_count; i++) {
            g3d_vertex *v = &model->parts[p].vertices[i];
            g3d_vec3 tangent = g3d_skin_direction(joints, &v->skin, g3d_v3(v->tangent[0], v->tangent[1], v->tangent[2]));
            v->position = g3d_skin_point(joints, &v->skin, v->position);
            v->normal = g3d_normalize(g3d_skin_direction(joints, &v->skin, v->normal));
            tangent = g3d_normalize(tangent);
            memcpy(v->tangent, &tangent, sizeof tangent);
        }
}

bool g3d_convex_hull(const g3d_vec3 *points, int count, g3d_mesh *out)
{
    g3d_vec3 corner[26];
    int corners = 0;
    g3d_bounds bounds = g3d_bounds_empty();
    for (int i = 0; i < count; i++)
        g3d_bounds_add(&bounds, points[i]);
    float size = count ? g3d_length(g3d_sub(bounds.max, bounds.min)) : 0;
    float tolerance = 1e-4f * size;
    /* The furthest point in each of 26 directions. */
    for (int i = 0; i < 27 && count; i++) {
        /* Slightly uneven, so that ties break the same way everywhere. */
        g3d_vec3 d = g3d_v3((float)(i % 3 - 1), (float)(i / 3 % 3 - 1) * 1.001f, (float)(i / 9 - 1) * 1.002f);
        if (i == 13)
            continue;
        int best = 0;
        for (int p = 1; p < count; p++)
            if (g3d_dot(points[p], d) > g3d_dot(points[best], d))
                best = p;
        bool known = false;
        for (int k = 0; k < corners && !known; k++)
            known = g3d_length(g3d_sub(corner[k], points[best])) <= tolerance;
        if (!known)
            corner[corners++] = points[best];
    }

    /* Start from the largest tetrahedron, then add the other corners. */
    int start[4] = { 0, 0, 0, 0 };
    float largest = 0;
    for (int a = 0; a < corners; a++)
        for (int b = a + 1; b < corners; b++)
            for (int c = b + 1; c < corners; c++)
                for (int d = c + 1; d < corners; d++) {
                    float volume = g3d_dot(g3d_sub(corner[d], corner[a]), g3d_cross(g3d_sub(corner[b], corner[a]),
                                                                                  g3d_sub(corner[c], corner[a])));
                    if (fabsf(volume) > largest) {
                        largest = fabsf(volume);
                        start[0] = a, start[1] = volume < 0 ? b : c, start[2] = volume < 0 ? c : b, start[3] = d;
                    }
                }
    if (largest <= 1e-6f * size * size * size)
        return g3d_fail("the shape is flat, so it has no collision hull; use collision 'box' or 'none'");

    int faces[256][3], face_count = 0;
    static const int sides[4][3] = { { 0, 1, 2 }, { 0, 3, 1 }, { 1, 3, 2 }, { 2, 3, 0 } };
    for (int i = 0; i < 4; i++, face_count++)
        for (int k = 0; k < 3; k++)
            faces[face_count][k] = start[sides[i][k]];
    for (int p = 0; p < corners; p++) {
        bool edge[26][26] = { { false } };
        int kept = 0;
        bool outside = false;
        for (int f = 0; f < face_count; f++) {
            const int *t = faces[f];
            g3d_vec3 normal = g3d_normalize(g3d_cross(g3d_sub(corner[t[1]], corner[t[0]]),
                                                      g3d_sub(corner[t[2]], corner[t[0]])));
            if (g3d_dot(normal, g3d_sub(corner[p], corner[t[0]])) > tolerance) {
                outside = true;
                for (int k = 0; k < 3; k++)
                    edge[t[k]][t[(k + 1) % 3]] = true;
            } else {
                memmove(faces[kept++], t, sizeof faces[0]);
            }
        }
        face_count = kept;
        for (int a = 0; outside && a < corners; a++)
            for (int b = 0; b < corners; b++)
                if (edge[a][b] && !edge[b][a] && face_count < 256) {
                    faces[face_count][0] = a, faces[face_count][1] = b, faces[face_count++][2] = p;
                }
    }
    for (int i = 0; i < corners; i++)
        g3d_mesh_vertex(out, corner[i]);
    for (int f = 0; f < face_count; f++)
        g3d_mesh_face(out, faces[f], 3, NULL);
    g3d_mesh_remove_unused(out);
    return true;
}
