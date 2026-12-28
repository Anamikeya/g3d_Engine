#include "animation.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Tracks ---- */

static g3d_track *find_track(const g3d_clip *clip, int joint, g3d_channel channel)
{
    for (int t = 0; t < clip->track_count; t++)
        if (clip->tracks[t].joint == joint && clip->tracks[t].channel == channel)
            return &clip->tracks[t];
    return NULL;
}

static void add_key(g3d_track *track, float time, const float *value)
{
    G3D_RESERVE(track->keys, track->capacity, track->count + 1);
    g3d_key *key = &track->keys[track->count++];
    memset(key, 0, sizeof *key);
    key->time = time;
    memcpy(key->value, value, (track->channel == G3D_TURN ? 4 : 3) * sizeof *value);
}

void g3d_clip_key(g3d_clip *clip, int joint, g3d_channel channel, float time, const float *value)
{
    g3d_track *track = find_track(clip, joint, channel);
    if (!track) {
        G3D_RESERVE(clip->tracks, clip->track_capacity, clip->track_count + 1);
        track = &clip->tracks[clip->track_count++];
        memset(track, 0, sizeof *track);
        track->joint = joint;
        track->channel = channel;
    }
    add_key(track, time, value);
}

void g3d_clip_turn(g3d_clip *clip, int joint, float time, g3d_quat turn)
{
    const float value[4] = { turn.x, turn.y, turn.z, turn.w };
    g3d_clip_key(clip, joint, G3D_TURN, time, value);
}

void g3d_clip_move(g3d_clip *clip, int joint, float time, g3d_vec3 move)
{
    const float value[3] = { move.x, move.y, move.z };
    g3d_clip_key(clip, joint, G3D_MOVE, time, value);
}

void g3d_clip_drop_track(g3d_clip *clip, int joint, g3d_channel channel)
{
    g3d_track *track = find_track(clip, joint, channel);
    if (!track)
        return;
    free(track->keys);
    *track = clip->tracks[--clip->track_count];
}

static g3d_quat as_quat(const float *v)
{
    g3d_quat q = { v[0], v[1], v[2], v[3] };
    return q;
}

static void blend(g3d_channel channel, const g3d_key *a, const g3d_key *b, float time, float *out)
{
    float t = b->time > a->time ? g3d_clamp((time - a->time) / (b->time - a->time), 0, 1) : 1;
    if (channel == G3D_TURN) {
        g3d_quat q = g3d_quat_blend(as_quat(a->value), as_quat(b->value), t);
        memcpy(out, &q, sizeof q);
        return;
    }
    for (int i = 0; i < 3; i++)
        out[i] = a->value[i] + t * (b->value[i] - a->value[i]);
}

static void sample_track(const g3d_track *track, float time, float *out)
{
    int low = 0, high = track->count - 1; /* the keys around this moment */
    while (high - low > 1) {
        int middle = (low + high) / 2;
        if (track->keys[middle].time <= time)
            low = middle;
        else
            high = middle;
    }
    if (time <= track->keys[low].time)
        high = low;
    blend(track->channel, &track->keys[low], &track->keys[high], time, out);
}

void g3d_clip_sample(const g3d_clip *clip, float time, g3d_pose *pose)
{
    for (int t = 0; t < clip->track_count; t++) {
        const g3d_track *track = &clip->tracks[t];
        g3d_pose *joint = &pose[track->joint];
        float value[4];
        if (!track->count)
            continue;
        sample_track(track, time, value);
        if (track->channel == G3D_TURN)
            joint->turn = as_quat(value);
        else
            memcpy(track->channel == G3D_MOVE ? &joint->move : &joint->scale, value, 3 * sizeof *value);
    }
}

float g3d_clip_jump(const g3d_scene *scene, const g3d_clip *clip)
{
    float most = 0;
    g3d_matrix *start = g3d_alloc((size_t)scene->joint_count * 2 + 1, sizeof *start), *end = start + scene->joint_count;
    for (int i = 0; i < 2; i++) {
        g3d_pose *pose = g3d_pose_new(scene);
        g3d_clip_sample(clip, i ? clip->length : 0, pose);
        g3d_pose_matrices(scene, pose, i ? end : start);
        free(pose);
    }
    for (int j = 0; j < scene->joint_count; j++) {
        /* A bone's far end also shows how it turned. */
        const g3d_joint *joint = &scene->joints[j];
        float reach = joint->has_tail ? g3d_length(g3d_sub(joint->tail, joint->at)) : 0;
        reach = reach > 0 ? reach : joint->parent >= 0 ? g3d_length(g3d_sub(joint->at, scene->joints[joint->parent].at)) : 1;
        for (int k = 0; k < 4; k++) {
            g3d_vec3 p = joint->at;
            p.x += k == 1 ? reach : 0;
            p.y += k == 2 ? reach : 0;
            p.z += k == 3 ? reach : 0;
            const g3d_skin whole = { { (uint8_t)j, 0, 0, 0 }, { 255, 0, 0, 0 } };
            most = fmaxf(most, g3d_length(g3d_sub(g3d_skin_point(start, &whole, p), g3d_skin_point(end, &whole, p))));
        }
    }
    free(start);
    return most;
}

/* Small enough that nobody sees the difference. */
static bool close_enough(g3d_channel channel, const float *a, const float *b, float size)
{
    if (channel == G3D_TURN)
        return g3d_quat_angle(as_quat(a), as_quat(b)) < 0.1f;
    float limit = channel == G3D_MOVE ? 2e-4f * size : 1e-3f;
    return fabsf(a[0] - b[0]) <= limit && fabsf(a[1] - b[1]) <= limit && fabsf(a[2] - b[2]) <= limit;
}

bool g3d_track_is_rest(const g3d_track *track, float size)
{
    static const float rest[G3D_CHANNEL_COUNT][4] = { { 0, 0, 0, 1 }, { 0, 0, 0, 0 }, { 1, 1, 1, 0 } };
    for (int k = 0; k < track->count; k++)
        if (!close_enough(track->channel, track->keys[k].value, rest[track->channel], size))
            return false;
    return true;
}

g3d_track g3d_track_reduce(const g3d_track *track, float size)
{
    g3d_track out = { .joint = track->joint, .channel = track->channel };
    if (!track->count)
        return out;
    const g3d_key *keys = track->keys;
    add_key(&out, keys[0].time, keys[0].value);
    bool still = true;
    for (int k = 1; k < track->count && still; k++)
        still = close_enough(track->channel, keys[k].value, keys[0].value, size);
    for (int from = 0; !still && from < track->count - 1;) {
        /* As far as a straight blend still passes by every key between. */
        int to = from + 1;
        for (bool fits = true; fits && to + 1 < track->count && to - from < 200;) {
            for (int k = from + 1; k <= to && fits; k++) {
                float value[4];
                blend(track->channel, &keys[from], &keys[to + 1], keys[k].time, value);
                fits = close_enough(track->channel, value, keys[k].value, size);
            }
            to += fits;
        }
        add_key(&out, keys[to].time, keys[to].value);
        from = to;
    }
    return out;
}

/* ---- Curves ---- */

static float limited_slope(float before, float after)
{
    return before * after <= 0 ? 0 : 2 * before * after / (before + after);
}

float g3d_curve(const float *times, const float *values, int count, float period, float time)
{
    if (count < 2 || time <= times[0] || time >= times[count - 1])
        return count && time >= times[count - 1] ? values[count - 1] : values[0];
    int i = 0;
    while (times[i + 1] < time)
        i++;
    float slope[2], step = times[i + 1] - times[i], own = (values[i + 1] - values[i]) / step;
    for (int side = 0; side < 2; side++) {
        int before = i + side - 1; /* the piece before this point, and after it */
        bool edge = side ? i + 2 >= count : i == 0;
        if (edge && period <= 0) {
            slope[side] = 0;
            continue;
        }
        before = before < 0 ? count - 2 : before;
        int after = i + side >= count - 1 ? 0 : i + side;
        slope[side] = limited_slope((values[before + 1] - values[before]) / (times[before + 1] - times[before]),
                                    (values[after + 1] - values[after]) / (times[after + 1] - times[after]));
    }
    float t = (time - times[i]) / step;
    float ease = t * t * (3 - 2 * t);
    return values[i] + ease * own * step + step * t * (1 - t) * ((1 - t) * slope[0] - t * slope[1]);
}

/* ---- Bodies ---- */

const char *const g3d_role_names[G3D_ROLE_COUNT] = { "hips", "spine", "chest", "neck", "head", "arm_l", "arm_r", "elbow_l", "elbow_r",
                                                     "hand_l", "hand_r", "leg_l", "leg_r", "knee_l", "knee_r", "foot_l", "foot_r" };

/* A name without its side, in small letters. The side is 1 for left, 2 for right. */
static int plain_name(const char *name, char out[G3D_NAME_MAX])
{
    const char *colon = strrchr(name, ':'); /* "mixamorig:LeftArm" */
    int length = 0, side = 0;
    for (const char *c = colon ? colon + 1 : name; *c; c++)
        if (isalnum((unsigned char)*c))
            out[length++] = (char)tolower((unsigned char)*c);
    out[length] = 0;
    char last = 0, before = 0;
    for (const char *c = name; *c; c++) {
        before = last;
        last = *c;
    }
    if (strstr(out, "left") || strstr(out, "right")) {
        side = strstr(out, "left") ? 1 : 2;
        char *word = strstr(out, side == 1 ? "left" : "right");
        size_t size = side == 1 ? 4 : 5;
        memmove(word, word + size, strlen(word + size) + 1);
    } else if (length > 1 && !isalnum((unsigned char)before) && strchr("lLrR", last)) {
        side = strchr("lL", last) ? 1 : 2;
        out[length - 1] = 0;
    }
    return side;
}

void g3d_find_roles(const g3d_scene *scene, int root, int roles[G3D_ROLE_COUNT])
{
    /* Best first. In many skeletons "leg" is the lower one, if there is an upper leg. */
    static const struct { g3d_role role; const char *names[7]; } known[] = {
        { G3D_HIPS, { "hips", "hip", "pelvis" } },
        { G3D_SPINE, { "spine", "spine1", "spine01", "abdomen", "torso" } },
        { G3D_CHEST, { "chest", "upperchest", "spine2", "spine02", "spine03", "spine3" } },
        { G3D_NECK, { "neck", "neck01" } },
        { G3D_HEAD, { "head" } },
        { G3D_ARM_L, { "upperarm", "uparm", "arm" } },
        { G3D_ELBOW_L, { "elbow", "forearm", "lowerarm" } },
        { G3D_HAND_L, { "hand", "wrist" } },
        { G3D_LEG_L, { "thigh", "upperleg", "upleg", "leg" } },
        { G3D_KNEE_L, { "knee", "shin", "calf", "lowerleg", "leg" } },
        { G3D_FOOT_L, { "foot", "ankle" } },
    };
    for (int r = 0; r < G3D_ROLE_COUNT; r++)
        roles[r] = -1;
    for (size_t k = 0; k < sizeof known / sizeof *known; k++) {
        bool pair = known[k].role >= G3D_ARM_L;
        for (int side = pair ? 1 : 0; side <= (pair ? 2 : 0); side++) {
            int *role = &roles[known[k].role + (side == 2 ? 1 : 0)];
            for (int n = 0; n < 7 && known[k].names[n] && *role < 0; n++)
                for (int j = 0; j < scene->joint_count && *role < 0; j++) {
                    char name[G3D_NAME_MAX];
                    bool taken = false;
                    for (int r = 0; r < G3D_ROLE_COUNT; r++)
                        taken = taken || roles[r] == j;
                    if (!taken && g3d_joint_is_under(scene, j, root) && plain_name(scene->joints[j].name, name) == side &&
                        !strcmp(name, known[k].names[n]))
                        *role = j;
                }
        }
    }
}

typedef struct {
    float thigh, shin;         /* lengths, seen from the side */
    float thigh_at, shin_at;   /* angles at rest: 0 hangs down, forward is positive */
    g3d_vec3 hip, ankle;
    float ground, heel, toe;   /* of the sole; heel and toe compared with the ankle */
} leg;

static float swing_angle(g3d_vec3 v) { return atan2f(v.z, -v.y); }

/* The part of the model that touches the ground tells how the foot rolls. */
static bool measure_leg(const g3d_scene *scene, int root, int hip, int knee, int foot, leg *out)
{
    const g3d_joint *h = &scene->joints[hip], *k = &scene->joints[knee], *f = &scene->joints[foot];
    g3d_vec3 thigh = g3d_sub(k->at, h->at), shin = g3d_sub(f->at, k->at);
    out->hip = h->at;
    out->ankle = f->at;
    out->thigh = hypotf(thigh.y, thigh.z);
    out->shin = hypotf(shin.y, shin.z);
    out->thigh_at = swing_angle(thigh);
    out->shin_at = swing_angle(shin);
    if (out->thigh < 1e-5f || out->shin < 1e-5f || h->at.y <= f->at.y)
        return g3d_fail("the legs must stand upright in the rest pose, from '%s' down to '%s'", h->name, f->name);

    float length = out->thigh + out->shin;
    out->ground = f->has_tail ? fminf(f->at.y, f->tail.y) : f->at.y;
    out->heel = -0.05f * length;
    out->toe = f->has_tail ? f->tail.z - f->at.z : 0.2f * length;
    for (int pass = 0; pass < 2; pass++) {
        bool found = false;
        for (int o = 0; o < scene->object_count; o++) {
            const g3d_object *object = &scene->objects[o];
            if (object->root != root)
                continue;
            g3d_skin *skin = g3d_skin_object(scene, object);
            for (int v = 0; v < object->mesh.vert_count; v++) {
                g3d_vec3 p = object->mesh.verts[v];
                if (!g3d_joint_is_under(scene, skin[v].joint[0], foot))
                    continue;
                if (!pass) {
                    out->ground = found ? fminf(out->ground, p.y) : p.y;
                } else if (p.y < out->ground + 0.04f * length) {
                    out->heel = found ? fminf(out->heel, p.z - f->at.z) : p.z - f->at.z;
                    out->toe = found ? fmaxf(out->toe, p.z - f->at.z) : p.z - f->at.z;
                } else {
                    continue;
                }
                found = true;
            }
            free(skin);
        }
    }
    return true;
}

/* The ankle's place when the foot is pitched and still touches the ground. `at`
   is where the ankle would be with a flat foot. */
static g3d_vec3 rolled(const leg *l, float at, float pitch, float lift)
{
    float height = l->ankle.y - l->ground, c = cosf(pitch), s = sinf(pitch), edge = pitch < 0 ? l->heel : l->toe;
    /* Where that edge of the sole ends up, seen from the ankle. */
    float down = -height * c - edge * s, along = -height * s + edge * c;
    return g3d_v3(l->ankle.x, l->ground - down + lift, at + edge - along);
}

static float reach_of(const leg *l, g3d_vec3 ankle, float hips_y)
{
    return hypotf(ankle.y - l->hip.y - hips_y, ankle.z - l->hip.z) / (l->thigh + l->shin);
}

static void bend_leg(const leg *l, g3d_vec3 ankle, float hips_y, float pitch, float turns[3])
{
    g3d_vec3 to = g3d_sub(ankle, g3d_v3(ankle.x, l->hip.y + hips_y, l->hip.z));
    float longest = (l->thigh + l->shin) * 0.9995f, shortest = fabsf(l->thigh - l->shin) * 1.001f + 1e-6f;
    float far = g3d_clamp(hypotf(to.y, to.z), shortest, longest);
    float at_hip = acosf(g3d_clamp((l->thigh * l->thigh + far * far - l->shin * l->shin) / (2 * l->thigh * far), -1, 1));
    float thigh = swing_angle(to) + at_hip; /* the knee points forward */
    g3d_vec3 end = g3d_mul(g3d_normalize(g3d_v3(0, to.y, to.z)), far);
    g3d_vec3 shin = g3d_sub(end, g3d_v3(0, -cosf(thigh) * l->thigh, sinf(thigh) * l->thigh));
    /* Turning around X by an angle swings a bone back by the same. */
    float thigh_turn = l->thigh_at - thigh, shin_turn = l->shin_at - swing_angle(shin);
    turns[0] = thigh_turn;
    turns[1] = shin_turn - thigh_turn;
    turns[2] = pitch - shin_turn;
}

static g3d_quat about_x(float radians) { return g3d_quat_from_degrees(g3d_v3(radians * 180 / G3D_PI, 0, 0)); }

typedef struct {
    float stance;     /* share of the cycle a foot is on the ground */
    float stride;     /* metres per cycle, for a leg of one metre */
    float length;     /* seconds, for a leg of one metre */
    float back;       /* how far behind the hips the foot is halfway, for a leg of one metre */
    float bob, lean, twist, swing, elbow;
    float pitch[8][2], lift[5][2]; /* over the cycle; degrees, and metres for a leg of one metre */
} gait_style;

static const gait_style styles[] = {
    [G3D_IDLE] = { .stance = 1, .length = 3.2f, .elbow = 14 },
    [G3D_WALK] = { .stance = 0.6f, .stride = 1.35f, .length = 1.2f, .back = 0.08f, .bob = 0.026f, .lean = 3, .twist = 6, .swing = 22, .elbow = 20,
                   .pitch = { { 0, -16 }, { 0.09f, 0 }, { 0.36f, 0 }, { 0.6f, 38 }, { 0.68f, 42 }, { 0.86f, -8 }, { 0.95f, -17 }, { 1, -16 } },
                   .lift = { { 0, 0 }, { 0.6f, 0 }, { 0.76f, 0.05f }, { 0.9f, 0.03f }, { 1, 0 } } },
    [G3D_RUN] = { .stance = 0.36f, .stride = 2.6f, .length = 0.78f, .back = 0.2f, .bob = 0.04f, .lean = 16, .twist = 10, .swing = 42, .elbow = 85,
                  .pitch = { { 0, -6 }, { 0.06f, 0 }, { 0.2f, 4 }, { 0.36f, 42 }, { 0.5f, 75 }, { 0.72f, 25 }, { 0.92f, -8 }, { 1, -6 } },
                  .lift = { { 0, 0 }, { 0.36f, 0 }, { 0.62f, 0.3f }, { 0.84f, 0.16f }, { 1, 0 } } },
};

static float table(const float (*points)[2], int count, float at)
{
    float times[8], values[8];
    for (int i = 0; i < count; i++) {
        times[i] = points[i][0];
        values[i] = points[i][1];
    }
    return g3d_curve(times, values, count, 1, at);
}

/* The foot at a moment of its own cycle, which starts when the heel lands. */
static g3d_vec3 foot_at(const leg *l, const gait_style *style, float phase, float stride, float *pitch)
{
    *pitch = 0;
    if (style->stance >= 1)
        return l->ankle;
    phase -= floorf(phase);
    float size = l->thigh + l->shin, on = style->stance, range = stride * on, along;
    if (phase < on) {
        along = range * (0.5f - phase / on);
    } else {
        /* Leaves and lands at the speed of the ground, so nothing jerks. */
        float t = (phase - on) / (1 - on), slope = -stride * (1 - on), t2 = t * t, t3 = t2 * t;
        along = range * (-0.5f * (2 * t3 - 3 * t2 + 1) + 0.5f * (3 * t2 - 2 * t3)) + slope * (t3 - 2 * t2 + t + t3 - t2);
    }
    *pitch = g3d_radians(table(style->pitch, 8, phase));
    return rolled(l, l->ankle.z + along - style->back * size, *pitch, size * table(style->lift, 5, phase));
}

static float hips_height(const gait_style *style, float size, float phase)
{
    /* Walking is highest over the standing foot, running in the air. */
    float top = style->stance > 0.5f ? style->stance / 2 : style->stance + (0.5f - style->stance) / 2;
    return style->bob * size * cosf(4 * G3D_PI * (phase - top));
}

/* Turns an arm from wherever the rest pose holds it down to the side. */
static void hang_arm(const g3d_scene *scene, const int *roles, int side, float swing, float elbow, float time, g3d_clip *clip)
{
    int arm = roles[G3D_ARM_L + side], fore = roles[G3D_ELBOW_L + side], hand = roles[G3D_HAND_L + side];
    if (arm < 0)
        return;
    const g3d_joint *a = &scene->joints[arm];
    float out = a->at.x < 0 ? -1.0f : 1.0f;
    int next = fore >= 0 ? fore : hand;
    g3d_vec3 rest = next >= 0 ? g3d_sub(scene->joints[next].at, a->at) : g3d_sub(a->tail, a->at);
    if (next < 0 && !a->has_tail)
        return;
    g3d_quat upper = g3d_quat_between(rest, g3d_v3(0.2f * out, -cosf(swing), sinf(swing)));
    g3d_clip_turn(clip, arm, time, upper);
    if (fore < 0)
        return;
    const g3d_joint *f = &scene->joints[fore];
    if (hand < 0 && !f->has_tail)
        return;
    g3d_vec3 lower = g3d_sub(hand >= 0 ? scene->joints[hand].at : f->tail, f->at);
    float bend = swing + elbow;
    /* A bent arm comes in front of the body. */
    g3d_quat whole = g3d_quat_between(g3d_quat_rotate(upper, lower), g3d_v3((0.08f - 0.25f * sinf(elbow)) * out, -cosf(bend), sinf(bend)));
    /* The bend is known in the scene's axes, and has to be told in the arm's. */
    g3d_clip_turn(clip, fore, time, g3d_quat_mul(g3d_quat_inverse(upper), g3d_quat_mul(whole, upper)));
}

bool g3d_make_gait(const g3d_scene *scene, int root, const int roles[G3D_ROLE_COUNT], g3d_gait gait, float *length,
                   float *stride, g3d_clip *clip)
{
    const gait_style *style = &styles[gait];
    leg legs[2];
    bool has_legs = true;
    for (int r = G3D_LEG_L; r <= G3D_FOOT_R; r++)
        if (roles[r] < 0) {
            has_legs = false;
            if (gait != G3D_IDLE)
                return g3d_fail("no joint for '%s' was found; tell which one it is with 'joints', like {\"%s\": \"name\"}",
                                g3d_role_names[r], g3d_role_names[r]);
        }
    float size = 1, drop = 0;
    if (has_legs) {
        for (int s = 0; s < 2; s++)
            if (!measure_leg(scene, root, roles[G3D_LEG_L + s], roles[G3D_KNEE_L + s], roles[G3D_FOOT_L + s], &legs[s]))
                return false;
        size = legs[0].thigh + legs[0].shin;
    }
    int hips = roles[G3D_HIPS] >= 0 ? roles[G3D_HIPS] : root;
    if (has_legs && (!g3d_joint_is_under(scene, roles[G3D_LEG_L], hips) || !g3d_joint_is_under(scene, roles[G3D_LEG_R], hips)))
        hips = root;
    if (*length <= 0) /* longer legs swing more slowly */
        *length = gait == G3D_IDLE ? style->length : style->length * sqrtf(g3d_clamp(size, 0.01f, 100));
    *length = g3d_clamp(*length, 0.1f, G3D_CLIP_SECONDS);
    if (*stride <= 0)
        *stride = style->stride * size;

    int frames = (int)ceilf(*length * G3D_FRAMES_PER_SECOND);
    frames = frames < 12 ? 12 : frames;
    /* Lower the hips until the legs reach the ground all the time. */
    for (bool reached = !has_legs; !reached && drop < 0.4f * size; ) {
        reached = true;
        drop += 0.004f * size;
        for (int i = 0; i < 96 && reached; i++)
            for (int s = 0; s < 2; s++) {
                float phase = (float)i / 96, pitch, own = phase + 0.5f * (float)s;
                g3d_vec3 ankle = foot_at(&legs[s], style, own, *stride, &pitch);
                reached = reached && reach_of(&legs[s], ankle, hips_height(style, size, phase) - drop) < 0.998f;
            }
    }
    if (drop >= 0.4f * size)
        return g3d_fail("a stride of %.3g metres is too long for legs of %.3g metres", *stride, size);

    clip->length = *length;
    clip->loop = true;
    for (int i = 0; i <= frames; i++) {
        float phase = (float)i / (float)frames, time = phase * *length, turn = 2 * G3D_PI * phase;
        float breath = gait == G3D_IDLE ? 0.5f - 0.5f * cosf(turn) : 0;
        float hips_y = hips_height(style, size, phase) - drop - 0.004f * size * breath;
        for (int s = 0; s < 2 && has_legs; s++) {
            float pitch, turns[3];
            g3d_vec3 ankle = foot_at(&legs[s], style, phase + 0.5f * (float)s, *stride, &pitch);
            bend_leg(&legs[s], ankle, hips_y, pitch, turns);
            g3d_clip_turn(clip, roles[G3D_LEG_L + s], time, about_x(turns[0]));
            g3d_clip_turn(clip, roles[G3D_KNEE_L + s], time, about_x(turns[1]));
            g3d_clip_turn(clip, roles[G3D_FOOT_L + s], time, about_x(turns[2]));
        }
        if (has_legs)
            g3d_clip_move(clip, hips, time, g3d_v3(0, hips_y, 0));

        /* The chest turns against the legs, and the head looks ahead. */
        float twist = style->twist * -cosf(turn), lean = style->lean, roll = 0.25f * style->twist * sinf(turn);
        int spine = roles[G3D_SPINE], chest = roles[G3D_CHEST], neck = roles[G3D_NECK], head = roles[G3D_HEAD];
        spine = spine == hips ? -1 : spine;
        g3d_vec3 above = g3d_v3(0, 0, 0); /* how far the neck has been turned */
        float parts = (spine >= 0 ? 1.0f : 0.0f) + (chest >= 0 ? 1.0f : 0.0f);
        for (int k = 0; k < 2; k++) {
            int joint = k ? chest : spine;
            if (joint < 0)
                continue;
            g3d_vec3 d = g3d_v3((lean - 2.0f * breath) / parts, twist / parts, roll / parts);
            above = g3d_add(above, d);
            g3d_clip_turn(clip, joint, time, g3d_quat_from_degrees(d));
        }
        float share = neck >= 0 && head >= 0 ? 0.5f : 1;
        for (int k = 0; k < 2; k++) {
            int joint = k ? head : neck;
            if (joint >= 0)
                g3d_clip_turn(clip, joint, time, g3d_quat_from_degrees(g3d_mul(above, -share)));
        }
        for (int s = 0; s < 2; s++) {
            /* The left foot lands at the start of the cycle, with the left arm back. */
            float forward = (s ? 1.0f : -1.0f) * cosf(turn), swing = style->swing * forward + 2 * breath;
            float elbow = style->elbow + 0.4f * style->swing * (0.5f + 0.5f * forward) + 3 * breath;
            hang_arm(scene, roles, s, g3d_radians(swing - 0.35f * lean), g3d_radians(elbow), time, clip);
        }
    }
    return clip->track_count > 0 ||
           g3d_fail("no joints with known names were found; tell which they are with 'joints', like {\"chest\": \"name\"}");
}
