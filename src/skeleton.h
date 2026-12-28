/* Joints: which ones move each vertex, and posing a model with them. */
#ifndef G3D_SKELETON_H
#define G3D_SKELETON_H

#include "scene.h"

/* Moves points from the rest pose to where a joint puts them. */
typedef struct { g3d_vec3 x, y, z, at; } g3d_matrix;

/* Joints are turned only relative to their parent, so at rest none are turned. */
bool g3d_joint_is_under(const g3d_scene *scene, int joint, int root);
/* Weights for every vertex of an attached object. Vertices without weights of
   their own follow the nearest joints. The caller frees the list. */
g3d_skin *g3d_skin_object(const g3d_scene *scene, const g3d_object *object);

/* How a joint differs from its rest pose. */
typedef struct { g3d_quat turn; g3d_vec3 move, scale; } g3d_pose;

/* One for each joint, all at rest. The caller frees it. */
g3d_pose *g3d_pose_new(const g3d_scene *scene);
/* One matrix per joint. */
void g3d_pose_matrices(const g3d_scene *scene, const g3d_pose *pose, g3d_matrix *out);
g3d_vec3 g3d_skin_point(const g3d_matrix *joints, const g3d_skin *skin, g3d_vec3 p);
g3d_vec3 g3d_skin_direction(const g3d_matrix *joints, const g3d_skin *skin, g3d_vec3 d);

/* Adds a slim spike for every bone, to draw over a model. */
void g3d_skeleton_outline(const g3d_scene *scene, int root, const g3d_matrix *joints, g3d_mesh *out);

#endif
