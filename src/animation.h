/* Clips: moving joints over time, from keys or ready-made motions. */
#ifndef G3D_ANIMATION_H
#define G3D_ANIMATION_H

#include "skeleton.h"

#define G3D_FRAMES_PER_SECOND 30
#define G3D_CLIP_SECONDS 120 /* longest clip that can be made */

/* Adds a key at the end of the track for this joint and channel. */
void g3d_clip_key(g3d_clip *clip, int joint, g3d_channel channel, float time, const float *value);
void g3d_clip_turn(g3d_clip *clip, int joint, float time, g3d_quat turn);
void g3d_clip_move(g3d_clip *clip, int joint, float time, g3d_vec3 move);
void g3d_clip_drop_track(g3d_clip *clip, int joint, g3d_channel channel);

/* Changes `pose` to what the clip does at a moment. Joints without a track stay
   as they are. */
void g3d_clip_sample(const g3d_clip *clip, float time, g3d_pose *pose);
/* The furthest any joint is, in metres, between the start and the end. */
float g3d_clip_jump(const g3d_scene *scene, const g3d_clip *clip);
/* A copy without the keys that make no visible difference. `size` is that of
   the model. */
g3d_track g3d_track_reduce(const g3d_track *track, float size);
bool g3d_track_is_rest(const g3d_track *track, float size);

/* A smooth curve through points that never swings past them. With `period`
   the curve repeats, so that the slope at both ends is the same. */
float g3d_curve(const float *times, const float *values, int count, float period, float time);

typedef enum {
    G3D_HIPS, G3D_SPINE, G3D_CHEST, G3D_NECK, G3D_HEAD,
    G3D_ARM_L, G3D_ARM_R, G3D_ELBOW_L, G3D_ELBOW_R, G3D_HAND_L, G3D_HAND_R,
    G3D_LEG_L, G3D_LEG_R, G3D_KNEE_L, G3D_KNEE_R, G3D_FOOT_L, G3D_FOOT_R,
    G3D_ROLE_COUNT
} g3d_role;
extern const char *const g3d_role_names[G3D_ROLE_COUNT];
/* Finds the parts of a body by the usual names of their joints; -1 if missing. */
void g3d_find_roles(const g3d_scene *scene, int root, int roles[G3D_ROLE_COUNT]);

typedef enum { G3D_IDLE, G3D_WALK, G3D_RUN } g3d_gait;
/* A body with two legs that faces +Z. It moves on the spot and the game moves
   it. `length` and `stride`, the metres of one cycle, are chosen when 0, and
   set to what was used. */
bool g3d_make_gait(const g3d_scene *scene, int root, const int roles[G3D_ROLE_COUNT], g3d_gait gait, float *length,
                   float *stride, g3d_clip *clip);

#endif
