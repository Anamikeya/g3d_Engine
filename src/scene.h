/* What an agent is working on: named objects, materials and images. */
#ifndef G3D_SCENE_H
#define G3D_SCENE_H

#include "mesh.h"
#include "texture.h"

typedef struct {
    char name[G3D_NAME_MAX];
    g3d_mesh mesh;
    int root;       /* first joint of the skeleton that moves it, or -1 */
    float softness; /* how wide it bends around joints, up to 1 */
} g3d_object;

#define G3D_MAX_JOINTS 255

typedef struct {
    char name[G3D_NAME_MAX];
    int parent; /* earlier in the list, or -1 */
    g3d_vec3 at, tail;
    bool has_tail; /* for the last joint of a chain: where its bone ends */
    bool bone;     /* moves the vertices near it */
} g3d_joint;

/* What a clip changes about a joint, compared with the rest pose. */
typedef enum {
    G3D_TURN,  /* value is a quaternion */
    G3D_MOVE,  /* metres */
    G3D_SCALE, /* factors */
    G3D_CHANNEL_COUNT
} g3d_channel;

typedef struct { float time, value[4]; } g3d_key;

typedef struct {
    int joint;
    g3d_channel channel;
    g3d_key *keys; /* in order of time, with straight blends between them */
    int count, capacity;
} g3d_track;

typedef struct {
    char name[G3D_NAME_MAX];
    float length; /* seconds */
    bool loop;
    g3d_track *tracks; /* at most one per joint and channel */
    int track_count, track_capacity;
} g3d_clip;

typedef enum {
    G3D_MAP_COLOR,
    G3D_MAP_SURFACE, /* roughness in green, metallic in blue */
    G3D_MAP_NORMAL,
    G3D_MAP_OCCLUSION,
    G3D_MAP_EMISSIVE,
    G3D_MAP_COUNT
} g3d_map;

typedef enum { G3D_OPAQUE, G3D_MASK, G3D_BLEND } g3d_alpha;

typedef struct {
    char name[G3D_NAME_MAX];
    float color[4]; /* linear */
    float emissive[3];
    float metallic, roughness;
    int maps[G3D_MAP_COUNT]; /* index of an image, or -1 */
    g3d_alpha alpha;
    float alpha_cutoff;
    bool double_sided;
    int plants[2]; /* pattern in the upper and lower half, counted from 1; 0 is unknown */
    int cells; /* drawings along each side of a see-through image */
} g3d_material;

typedef struct {
    g3d_object *objects;
    g3d_material *materials;
    g3d_image **images;
    g3d_strip *strips;
    g3d_joint *joints;
    g3d_clip *clips;
    int object_count, object_capacity;
    int material_count, material_capacity;
    int image_count, image_capacity;
    int strip_count, strip_capacity;
    int joint_count, joint_capacity;
    int clip_count, clip_capacity;
    float shadow, shadow_reach; /* soft shadows stored in the vertices; 0 for none */
} g3d_scene;

g3d_scene g3d_scene_clone(const g3d_scene *scene);
void g3d_scene_free(g3d_scene *scene);

int g3d_scene_find_object(const g3d_scene *scene, const char *name);
/* Width of the image that carries a material's detail; 0 without one. */
int g3d_material_size(const g3d_scene *scene, int material);
int g3d_scene_find_material(const g3d_scene *scene, const char *name);
int g3d_scene_find_image(const g3d_scene *scene, const char *name);
int g3d_scene_find_joint(const g3d_scene *scene, const char *name);
int g3d_scene_find_clip(const g3d_scene *scene, const char *name);
int g3d_scene_find_strip(const g3d_scene *scene, int material, const char *name);
/* These take ownership of the mesh or image. Names must be new. */
g3d_object *g3d_scene_add_object(g3d_scene *scene, const char *name, g3d_mesh mesh);
int g3d_scene_add_material(g3d_scene *scene, g3d_material material);
int g3d_scene_add_image(g3d_scene *scene, g3d_image *image);
/* -1 when there are too many. */
int g3d_scene_add_joint(g3d_scene *scene, g3d_joint joint);
/* Replaces a clip with the same name, and takes ownership. */
void g3d_scene_put_clip(g3d_scene *scene, g3d_clip clip);
void g3d_clip_free(g3d_clip *clip);
int g3d_scene_add_strip(g3d_scene *scene, g3d_strip strip);
void g3d_scene_remove_object(g3d_scene *scene, int index);

g3d_material g3d_material_default(const char *name);
float g3d_to_linear(float srgb);
float g3d_to_srgb(float linear);

#endif
