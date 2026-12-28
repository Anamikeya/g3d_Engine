#include "skeleton.h"

#include <float.h>
#include <stdlib.h>
#include <string.h>

bool g3d_joint_is_under(const g3d_scene *scene, int joint, int root)
{
    while (joint >= 0 && joint != root)
        joint = scene->joints[joint].parent;
    return joint >= 0;
}

/* The line a joint moves: to its child number `index`, or to its own end. */
static bool bone_line(const g3d_scene *scene, int joint, int index, g3d_vec3 *end)
{
    const g3d_joint *j = &scene->joints[joint];
    int children = 0;
    for (int i = joint + 1; i < scene->joint_count; i++)
        if (scene->joints[i].parent == joint && children++ == index) {
            *end = scene->joints[i].at;
            return true;
        }
    if (index > children || (index == children && children && !j->has_tail))
        return false;
    *end = j->has_tail ? j->tail : j->at;
    if (!j->has_tail && j->parent >= 0) /* a guess: half as long as the bone before it */
        *end = g3d_add(j->at, g3d_mul(g3d_sub(j->at, scene->joints[j->parent].at), 0.5f));
    return true;
}

/* How far a joint's bones are from a point on the surface. `straight` ignores
   the way it faces. */
static float bone_distance(const g3d_scene *scene, int joint, g3d_vec3 p, g3d_vec3 normal, float *straight)
{
    float best = FLT_MAX;
    *straight = FLT_MAX;
    g3d_vec3 from = scene->joints[joint].at, end;
    for (int i = 0; bone_line(scene, joint, i, &end); i++) {
        g3d_vec3 line = g3d_sub(end, from);
        float along = g3d_clamp(g3d_dot(g3d_sub(p, from), line) / fmaxf(g3d_dot(line, line), 1e-12f), 0, 1);
        g3d_vec3 to = g3d_sub(g3d_add(from, g3d_mul(line, along)), p);
        float distance = g3d_length(to);
        /* A bone in front of the surface belongs to another part of the body,
           like the arm that hangs beside a chest. */
        float outside = distance > 0 ? g3d_dot(to, normal) / distance : 0;
        *straight = fminf(*straight, distance);
        best = fminf(best, distance * (1 + 4 * g3d_clamp(outside + 0.1f, 0, 1)));
    }
    return best;
}

/* Averages the weights of neighbours that are close together, which removes
   creases where the nearest joint changes. */
static void smooth_weights(const g3d_mesh *mesh, const float *reach, float *weights, int joints)
{
    size_t total = (size_t)mesh->vert_count * (size_t)joints;
    float *sum = g3d_alloc(total, sizeof *sum), *share = g3d_alloc((size_t)mesh->vert_count, sizeof *share);
    for (int pass = 0; pass < 3; pass++) {
        memset(sum, 0, total * sizeof *sum);
        memset(share, 0, (size_t)mesh->vert_count * sizeof *share);
        for (int f = 0; f < mesh->face_count; f++) {
            const g3d_face *face = &mesh->faces[f];
            for (int i = 0; i < face->count; i++) {
                int a = mesh->corners[face->first + i].vertex, b = mesh->corners[face->first + (i + 1) % face->count].vertex;
                float length = g3d_length(g3d_sub(mesh->verts[a], mesh->verts[b]));
                float near = 1 - length / (fminf(reach[a], reach[b]) + 1e-9f);
                if (near <= 0)
                    continue;
                share[a] += near;
                share[b] += near;
                for (int j = 0; j < joints; j++) {
                    sum[a * joints + j] += near * weights[b * joints + j];
                    sum[b * joints + j] += near * weights[a * joints + j];
                }
            }
        }
        for (int v = 0; v < mesh->vert_count; v++)
            for (int j = 0; j < joints && share[v] > 0; j++)
                weights[v * joints + j] = 0.5f * (weights[v * joints + j] + sum[v * joints + j] / share[v]);
    }
    free(share);
    free(sum);
}

/* Keeps the four strongest joints, in steps that add up to exactly 255. Rounding
   leans down, so that the strongest never ends below the second. */
static g3d_skin pack_weights(const float *weights, const int *joint_of, int joints)
{
    int best[4] = { -1, -1, -1, -1 };
    for (int j = 0; j < joints; j++)
        for (int k = 0; k < 4; k++)
            if (weights[j] > 0.004f && (best[k] < 0 || weights[j] > weights[best[k]])) {
                memmove(best + k + 1, best + k, (size_t)(3 - k) * sizeof *best);
                best[k] = j;
                break;
            }
    g3d_skin skin = { { 0 }, { 0 } };
    float total = 0;
    for (int k = 0; k < 4; k++)
        total += best[k] >= 0 ? weights[best[k]] : 0;
    int left = 255;
    for (int k = 3; k >= 0; k--) {
        if (best[k] < 0)
            continue;
        int share = k ? (int)(255 * weights[best[k]] / total + 0.25f) : left;
        skin.joint[k] = share ? (uint8_t)joint_of[best[k]] : 0;
        skin.weight[k] = (uint8_t)share;
        left -= share;
    }
    return skin;
}

g3d_skin *g3d_skin_object(const g3d_scene *scene, const g3d_object *object)
{
    const g3d_mesh *mesh = &object->mesh;
    g3d_skin *out = g3d_alloc((size_t)mesh->vert_count, sizeof *out);
    int *joint_of = g3d_alloc((size_t)scene->joint_count + 1, sizeof *joint_of), joints = 0, own = 0;
    for (int j = 0; j < scene->joint_count; j++)
        if (scene->joints[j].bone && g3d_joint_is_under(scene, j, object->root))
            joint_of[joints++] = j;
    if (!joints)
        joint_of[joints++] = object->root;
    for (int v = 0; mesh->skin && v < mesh->vert_count; v++) {
        out[v] = mesh->skin[v];
        own += out[v].weight[0] > 0;
    }
    if (own < mesh->vert_count) {
        g3d_vec3 *normals = g3d_alloc((size_t)mesh->vert_count, sizeof *normals);
        for (int f = 0; f < mesh->face_count; f++)
            for (int i = 0; i < mesh->faces[f].count; i++) {
                int v = mesh->corners[mesh->faces[f].first + i].vertex;
                normals[v] = g3d_add(normals[v], g3d_face_area_normal(mesh, f));
            }
        float *weights = g3d_alloc((size_t)mesh->vert_count * (size_t)joints, sizeof *weights);
        float *reach = g3d_alloc((size_t)mesh->vert_count, sizeof *reach), *distance = g3d_alloc((size_t)joints * 2, sizeof *distance);
        float *straight = distance + joints;
        for (int v = 0; v < mesh->vert_count; v++) {
            int nearest = 0;
            float closest = FLT_MAX;
            for (int j = 0; j < joints; j++) {
                distance[j] = bone_distance(scene, joint_of[j], mesh->verts[v], g3d_normalize(normals[v]), &straight[j]);
                closest = fminf(closest, straight[j]);
            }
            for (int j = 0; j < joints; j++) {
                /* The inside of a belt faces the body, and still belongs to it. */
                if (straight[j] > 2 * closest)
                    distance[j] = 5 * straight[j];
                nearest = distance[j] < distance[nearest] ? j : nearest;
            }
            /* Only joints next to the nearest one may help, so that one leg
               never pulls at the other. */
            int main_joint = joint_of[nearest];
            for (int j = 0; j < joints; j++) {
                int joint = joint_of[j];
                if (joint != main_joint && scene->joints[joint].parent != main_joint && scene->joints[main_joint].parent != joint)
                    continue;
                float ratio = (distance[nearest] + 1e-6f) / (distance[j] + 1e-6f);
                weights[v * joints + j] = powf(ratio, 2 / object->softness);
            }
            reach[v] = distance[nearest];
        }
        smooth_weights(mesh, reach, weights, joints);
        for (int v = 0; v < mesh->vert_count; v++)
            if (!out[v].weight[0])
                out[v] = pack_weights(weights + (size_t)v * (size_t)joints, joint_of, joints);
        free(distance);
        free(reach);
        free(weights);
        free(normals);
    }
    free(joint_of);
    return out;
}

/* ---- Posing ---- */

static g3d_vec3 turn(const g3d_matrix *m, g3d_vec3 d)
{
    return g3d_add(g3d_mul(m->x, d.x), g3d_add(g3d_mul(m->y, d.y), g3d_mul(m->z, d.z)));
}

g3d_pose *g3d_pose_new(const g3d_scene *scene)
{
    g3d_pose *pose = g3d_alloc((size_t)scene->joint_count + 1, sizeof *pose);
    for (int j = 0; j < scene->joint_count; j++) {
        pose[j].turn.w = 1;
        pose[j].scale = g3d_v3(1, 1, 1);
    }
    return pose;
}

void g3d_pose_matrices(const g3d_scene *scene, const g3d_pose *pose, g3d_matrix *out)
{
    /* Parents always come before their children in the list. */
    for (int j = 0; j < scene->joint_count; j++) {
        const g3d_pose *p = &pose[j];
        g3d_matrix m = { g3d_mul(g3d_quat_rotate(p->turn, g3d_v3(1, 0, 0)), p->scale.x),
                         g3d_mul(g3d_quat_rotate(p->turn, g3d_v3(0, 1, 0)), p->scale.y),
                         g3d_mul(g3d_quat_rotate(p->turn, g3d_v3(0, 0, 1)), p->scale.z), { 0, 0, 0 } };
        g3d_vec3 at = scene->joints[j].at, moved = g3d_add(at, p->move);
        int parent = scene->joints[j].parent;
        if (parent >= 0) {
            m.x = turn(&out[parent], m.x);
            m.y = turn(&out[parent], m.y);
            m.z = turn(&out[parent], m.z);
            moved = g3d_add(turn(&out[parent], moved), out[parent].at);
        }
        m.at = g3d_sub(moved, turn(&m, at));
        out[j] = m;
    }
}

g3d_vec3 g3d_skin_direction(const g3d_matrix *joints, const g3d_skin *skin, g3d_vec3 d)
{
    g3d_vec3 sum = { 0, 0, 0 };
    for (int i = 0; i < 4; i++)
        if (skin->weight[i])
            sum = g3d_add(sum, g3d_mul(turn(&joints[skin->joint[i]], d), (float)skin->weight[i] / 255));
    return skin->weight[0] ? sum : d;
}

g3d_vec3 g3d_skin_point(const g3d_matrix *joints, const g3d_skin *skin, g3d_vec3 p)
{
    g3d_vec3 sum = g3d_skin_direction(joints, skin, p);
    for (int i = 0; i < 4; i++)
        if (skin->weight[i])
            sum = g3d_add(sum, g3d_mul(joints[skin->joint[i]].at, (float)skin->weight[i] / 255));
    return sum;
}

void g3d_skeleton_outline(const g3d_scene *scene, int root, const g3d_matrix *joints, g3d_mesh *out)
{
    g3d_vec3 end;
    for (int j = 0; j < scene->joint_count; j++)
        for (int i = 0; g3d_joint_is_under(scene, j, root) && bone_line(scene, j, i, &end); i++) {
            g3d_vec3 from = scene->joints[j].at, line = g3d_sub(end, from);
            g3d_vec3 side = g3d_cross(line, fabsf(line.y) > 0.7f * g3d_length(line) ? g3d_v3(0, 0, 1) : g3d_v3(0, 1, 0));
            side = g3d_mul(g3d_normalize(side), 0.08f * g3d_length(line));
            g3d_vec3 other = g3d_mul(g3d_normalize(g3d_cross(line, side)), g3d_length(side));
            g3d_vec3 middle = g3d_lerp(from, end, 0.15f);
            const g3d_vec3 points[6] = { from, end, g3d_add(middle, side), g3d_add(middle, other), g3d_sub(middle, side),
                                         g3d_sub(middle, other) };
            int ids[6];
            for (int k = 0; k < 6; k++)
                ids[k] = g3d_mesh_vertex(out, g3d_add(turn(&joints[j], points[k]), joints[j].at));
            for (int k = 0; k < 4; k++) {
                const int near[3] = { ids[0], ids[2 + (k + 1) % 4], ids[2 + k] }, far[3] = { ids[1], ids[2 + k], ids[2 + (k + 1) % 4] };
                g3d_mesh_face(out, near, 3, NULL);
                g3d_mesh_face(out, far, 3, NULL);
            }
        }
}
