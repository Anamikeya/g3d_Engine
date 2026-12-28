/* Reading and writing glTF 2.0. */
#ifndef G3D_GLTF_H
#define G3D_GLTF_H

#include "model.h"

#include "cJSON.h"

#define G3D_MAX_LODS 4

typedef struct {
    const char *path;     /* of the .glb; NULL only measures */
    const char *name;     /* of the asset */
    const char *textures; /* folder beside the file for shared textures, or NULL to embed */
    int max_texture;
    const g3d_model *models; /* nearest first, at most G3D_MAX_LODS + 2 */
    int model_count;
    int root; /* first joint of the skeleton, or -1 */
    const bool *clips; /* which of the scene's clips to write, or NULL for none */
    const g3d_mesh *collisions;
    int collision_count;
    bool pack_meshes, pack_textures;
    /* Name the collision the way Godot turns into a body, and put it in the
       main scene. Without any models, the collision is all there is. */
    bool godot;
} g3d_export;

/* Adds file size, materials and textures to `report`, and problems worth
   knowing to `warnings`. */
bool g3d_gltf_write(const g3d_scene *scene, const g3d_export *options, cJSON *report, cJSON *warnings);

/* Adds the joints and clips, and one object per mesh in the default scene. With `confined`, files next
   to the model may be read, but nothing outside its folder. The names of the
   new objects go in `objects`. */
bool g3d_gltf_read(g3d_scene *scene, const char *path, bool confined, cJSON *objects, cJSON *warnings);

#endif
