#include "scene.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

g3d_scene g3d_scene_clone(const g3d_scene *scene)
{
    g3d_scene copy = *scene;
    copy.objects = g3d_copy(scene->objects, (size_t)scene->object_count, sizeof *scene->objects);
    copy.materials = g3d_copy(scene->materials, (size_t)scene->material_count, sizeof *scene->materials);
    copy.images = g3d_copy(scene->images, (size_t)scene->image_count, sizeof *scene->images);
    copy.strips = g3d_copy(scene->strips, (size_t)scene->strip_count, sizeof *scene->strips);
    copy.joints = g3d_copy(scene->joints, (size_t)scene->joint_count, sizeof *scene->joints);
    copy.clips = g3d_copy(scene->clips, (size_t)scene->clip_count, sizeof *scene->clips);
    copy.joint_capacity = scene->joint_count;
    copy.clip_capacity = scene->clip_count;
    copy.strip_capacity = scene->strip_count;
    copy.object_capacity = scene->object_count;
    copy.material_capacity = scene->material_count;
    copy.image_capacity = scene->image_count;
    for (int i = 0; i < copy.object_count; i++)
        copy.objects[i].mesh = g3d_mesh_clone(&scene->objects[i].mesh);
    for (int i = 0; i < copy.clip_count; i++) {
        g3d_clip *clip = &copy.clips[i];
        clip->tracks = g3d_copy(clip->tracks, (size_t)clip->track_count, sizeof *clip->tracks);
        clip->track_capacity = clip->track_count;
        for (int t = 0; t < clip->track_count; t++) {
            g3d_track *track = &clip->tracks[t];
            track->keys = g3d_copy(track->keys, (size_t)track->count, sizeof *track->keys);
            track->capacity = track->count;
        }
    }
    for (int i = 0; i < copy.image_count; i++)
        g3d_image_retain(copy.images[i]);
    return copy;
}

void g3d_clip_free(g3d_clip *clip)
{
    for (int t = 0; t < clip->track_count; t++)
        free(clip->tracks[t].keys);
    free(clip->tracks);
    memset(clip, 0, sizeof *clip);
}

void g3d_scene_free(g3d_scene *scene)
{
    for (int i = 0; i < scene->object_count; i++)
        g3d_mesh_free(&scene->objects[i].mesh);
    for (int i = 0; i < scene->image_count; i++)
        g3d_image_release(scene->images[i]);
    for (int i = 0; i < scene->clip_count; i++)
        g3d_clip_free(&scene->clips[i]);
    free(scene->clips);
    free(scene->objects);
    free(scene->materials);
    free(scene->images);
    free(scene->strips);
    free(scene->joints);
    memset(scene, 0, sizeof *scene);
}

int g3d_scene_find_object(const g3d_scene *scene, const char *name)
{
    for (int i = 0; i < scene->object_count; i++)
        if (!strcmp(scene->objects[i].name, name))
            return i;
    return -1;
}

int g3d_scene_find_material(const g3d_scene *scene, const char *name)
{
    for (int i = 0; i < scene->material_count; i++)
        if (!strcmp(scene->materials[i].name, name))
            return i;
    return -1;
}

int g3d_scene_find_image(const g3d_scene *scene, const char *name)
{
    for (int i = 0; i < scene->image_count; i++)
        if (!strcmp(scene->images[i]->name, name))
            return i;
    return -1;
}

int g3d_scene_find_joint(const g3d_scene *scene, const char *name)
{
    for (int i = 0; i < scene->joint_count; i++)
        if (!strcmp(scene->joints[i].name, name))
            return i;
    return -1;
}

int g3d_scene_find_clip(const g3d_scene *scene, const char *name)
{
    for (int i = 0; i < scene->clip_count; i++)
        if (!strcmp(scene->clips[i].name, name))
            return i;
    return -1;
}

int g3d_scene_find_strip(const g3d_scene *scene, int material, const char *name)
{
    for (int i = 0; i < scene->strip_count; i++)
        if (scene->strips[i].material == material && !strcmp(scene->strips[i].name, name))
            return i;
    return -1;
}

g3d_object *g3d_scene_add_object(g3d_scene *scene, const char *name, g3d_mesh mesh)
{
    G3D_RESERVE(scene->objects, scene->object_capacity, scene->object_count + 1);
    g3d_object *object = &scene->objects[scene->object_count++];
    snprintf(object->name, sizeof object->name, "%s", name);
    object->mesh = mesh;
    object->root = -1;
    object->softness = 0.5f;
    return object;
}

int g3d_scene_add_material(g3d_scene *scene, g3d_material material)
{
    G3D_RESERVE(scene->materials, scene->material_capacity, scene->material_count + 1);
    scene->materials[scene->material_count] = material;
    return scene->material_count++;
}

int g3d_scene_add_image(g3d_scene *scene, g3d_image *image)
{
    G3D_RESERVE(scene->images, scene->image_capacity, scene->image_count + 1);
    scene->images[scene->image_count] = image;
    return scene->image_count++;
}

int g3d_scene_add_strip(g3d_scene *scene, g3d_strip strip)
{
    G3D_RESERVE(scene->strips, scene->strip_capacity, scene->strip_count + 1);
    scene->strips[scene->strip_count] = strip;
    return scene->strip_count++;
}

int g3d_scene_add_joint(g3d_scene *scene, g3d_joint joint)
{
    if (scene->joint_count == G3D_MAX_JOINTS) {
        g3d_fail("there can be at most %d joints", G3D_MAX_JOINTS);
        return -1;
    }
    G3D_RESERVE(scene->joints, scene->joint_capacity, scene->joint_count + 1);
    scene->joints[scene->joint_count] = joint;
    return scene->joint_count++;
}

void g3d_scene_put_clip(g3d_scene *scene, g3d_clip clip)
{
    int known = g3d_scene_find_clip(scene, clip.name);
    if (known >= 0) {
        g3d_clip_free(&scene->clips[known]);
        scene->clips[known] = clip;
        return;
    }
    G3D_RESERVE(scene->clips, scene->clip_capacity, scene->clip_count + 1);
    scene->clips[scene->clip_count++] = clip;
}

void g3d_scene_remove_object(g3d_scene *scene, int index)
{
    g3d_mesh_free(&scene->objects[index].mesh);
    scene->object_count--;
    memmove(scene->objects + index, scene->objects + index + 1,
            (size_t)(scene->object_count - index) * sizeof *scene->objects);
}

g3d_material g3d_material_default(const char *name)
{
    g3d_material material = { 0 };
    snprintf(material.name, sizeof material.name, "%s", name);
    for (int i = 0; i < 4; i++)
        material.color[i] = 1;
    material.roughness = 0.8f;
    material.alpha_cutoff = 0.5f;
    for (int i = 0; i < G3D_MAP_COUNT; i++)
        material.maps[i] = -1;
    return material;
}

float g3d_to_linear(float s) { return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f); }
float g3d_to_srgb(float l) { return l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1 / 2.4f) - 0.055f; }

int g3d_material_size(const g3d_scene *scene, int material)
{
    if (material < 0)
        return 0;
    const int *maps = scene->materials[material].maps;
    int image = maps[G3D_MAP_COLOR] >= 0 ? maps[G3D_MAP_COLOR] : maps[G3D_MAP_NORMAL];
    return image < 0 ? 0 : scene->images[image]->width;
}
