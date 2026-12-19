/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* A scene's animations as an animation library - the `.anim` file the
 * engine plays, the same kind of asset as one keyed by hand:
 *
 *   { "fluxion_animation": 1, "animations": [ { "name", "length", "loop",
 *     "tracks": [ { "target", "bone" | "morph" | "humanoid" | "expression",
 *                   "property", "update", "keys": [ { "time", "value" } ] } ] } ] }
 *
 * Each channel is a track: of a bone, by its skeleton's entity and its
 * name; of a morph of the mesh a node's entity draws; or of a node's
 * entity's Transform3D. A track's target is the entity's path from the
 * model's root, as the scene is put together: what hangs from a bone
 * hangs from an entity under its skeleton's. A bone hung from its parent
 * bone through nodes that are no bones is baked with them, thirty times a
 * second. Read as a person's - a .vrma's always - a person's bones are
 * humanoid tracks in a person's own space, which play on any avatar, and
 * a .vrma's expressions and where it looks are tracks of their own. A
 * cubic spline is sampled thirty times a second. */

#include <ctype.h>
#include <stdio.h>

#include "import_internal.h"

#define LIBRARY_VERSION 1
/* The longest name a player holds, in bytes. */
#define NAME_LIMIT 56u
#define SAMPLES_PER_SECOND 30.0f
/* Two keys nearer than this are at one time. */
#define SAME_TIME 0.0005f
#define LOOP_SUFFIX "loop"
/* How far a thinned key may be from the key it was: a rotation's parts and
 * a place, of a bone a model's units are small to. */
#define THIN_TOLERANCE 0.0004f

enum { KIND_NODE, KIND_BONE, KIND_MORPH, KIND_HUMANOID, KIND_EXPRESSION };
enum { VALUE_NUMBER, VALUE_VEC3, VALUE_QUAT };

/* ---------------------------------------------------------------- text */

typedef struct text_builder {
    import_context *context;
    char *bytes;
    size_t length;
    size_t capacity;
} text_builder;

static void text_room(text_builder *text, size_t more)
{
    if (text->length + more + 1 <= text->capacity) return;
    size_t capacity = text->capacity > 0 ? text->capacity : 4096;
    while (capacity < text->length + more + 1) capacity *= 2;
    char *grown = import_scratch(text->context, capacity);
    if (text->length > 0) memcpy(grown, text->bytes, text->length);
    text->bytes = grown;
    text->capacity = capacity;
}

static void text_put(text_builder *text, const char *part)
{
    size_t length = strlen(part);
    text_room(text, length);
    memcpy(text->bytes + text->length, part, length);
    text->length += length;
}

static void put_number(text_builder *text, float value)
{
    char held[32];
    if (!isfinite(value)) value = 0;
    int written = snprintf(held, sizeof held, "%.9g", (double)value);
    text_room(text, (size_t)written);
    memcpy(text->bytes + text->length, held, (size_t)written);
    text->length += (size_t)written;
}

static void text_string(text_builder *text, const char *value)
{
    static const char hex[] = "0123456789abcdef";
    text_room(text, strlen(value) * 6 + 2);
    char *out = text->bytes + text->length;
    *out++ = '"';
    for (const unsigned char *letter = (const unsigned char *)value; *letter != 0; letter++) {
        if (*letter == '"' || *letter == '\\') {
            *out++ = '\\';
            *out++ = (char)*letter;
        } else if (*letter < 0x20) {
            *out++ = '\\', *out++ = 'u', *out++ = '0', *out++ = '0';
            *out++ = hex[*letter >> 4], *out++ = hex[*letter & 15];
        } else {
            *out++ = (char)*letter;
        }
    }
    *out++ = '"';
    text->length = (size_t)(out - text->bytes);
}

/* --------------------------------------------------------------- tracks */

typedef struct clip_key {
    float time;
    float value[4];
} clip_key;

typedef struct clip_track {
    uint32_t kind;
    const char *target;
    const char *name;             /* the bone's, morph's, person's bone's or expression's */
    const char *property;
    uint32_t value_kind;
    bool discrete;
    list keys;                    /* clip_key */
} clip_track;

typedef struct clip_reading {
    import_context *context;
    const fx_import_scene *scene;
    const int32_t *person;        /* a node for each of a person's bones, or NULL */
    quat facing;                  /* the way the file's person faces from +Z */
    const fx_import_motion *motion;
    int32_t *bone_skin;           /* the first skin each node is a bone of, or FX_IMPORT_NONE */
    int32_t *skeleton_of;         /* each skin's skeleton node, or FX_IMPORT_NONE */
    const char **paths;           /* each node's entity's path from the model's root */
    quat *rest_turns;             /* each node's turn at rest in the model */
    mat4 *rest_places;            /* each node's place at rest in the model */
    list tracks;                  /* clip_track, of the clip being made */
} clip_reading;

static clip_track *track_of(clip_reading *reading, uint32_t kind, const char *target, const char *name, const char *property, uint32_t value_kind)
{
    clip_track *tracks = LIST_AT(reading->tracks, clip_track);
    for (uint32_t at = 0; at < reading->tracks.count; at++) {
        clip_track *held = &tracks[at];
        if (held->kind == kind && strcmp(held->target, target) == 0 && strcmp(held->name, name) == 0 && strcmp(held->property, property) == 0) {
            held->keys.count = 0;
            return held;
        }
    }
    clip_track *made = LIST_PUSH(reading->context->scratch, &reading->tracks, clip_track);
    memset(made, 0, sizeof *made);
    made->kind = kind;
    made->target = target;
    made->name = name;
    made->property = property;
    made->value_kind = value_kind;
    return made;
}

static void push_key(clip_reading *reading, clip_track *track, float time, const float *value, uint32_t width)
{
    clip_key *key = LIST_PUSH(reading->context->scratch, &track->keys, clip_key);
    key->time = time;
    key->value[0] = key->value[1] = key->value[2] = 0, key->value[3] = 1;
    memcpy(key->value, value, sizeof(float) * width);
    if (track->value_kind == VALUE_QUAT) {
        quat turn = quat_norm((quat){ key->value[0], key->value[1], key->value[2], key->value[3] });
        key->value[0] = turn.x, key->value[1] = turn.y, key->value[2] = turn.z, key->value[3] = turn.w;
    }
}

/* A channel's keys: its own, or along a cubic spline thirty a second. */
static void keys_of(clip_reading *reading, const fx_import_channel *channel, clip_track *track)
{
    uint32_t width = channel->width;
    track->discrete = channel->interpolation == FX_IMPORT_STEP;
    if (channel->interpolation != FX_IMPORT_CUBIC) {
        for (uint32_t key = 0; key < channel->key_count; key++) push_key(reading, track, channel->times[key], channel->values + (size_t)key * width, width);
        return;
    }
    uint32_t per_key = width * 3;
    for (uint32_t key = 0; key < channel->key_count; key++) {
        const float *here = channel->values + (size_t)key * per_key;
        float time = channel->times[key];
        push_key(reading, track, time, here + width, width);
        if (key + 1 == channel->key_count) break;
        const float *next = here + per_key;
        float span = channel->times[key + 1] - time;
        uint32_t steps = (uint32_t)maxf(1, ceilf(span * SAMPLES_PER_SECOND));
        for (uint32_t step = 1; step < steps; step++) {
            float share = (float)step / (float)steps, share2 = share * share, share3 = share2 * share;
            float out[4];
            for (uint32_t part = 0; part < width; part++)
                out[part] = (2 * share3 - 3 * share2 + 1) * here[width + part] + span * (share3 - 2 * share2 + share) * here[2 * width + part] +
                            (-2 * share3 + 3 * share2) * next[width + part] + span * (share3 - share2) * next[part];
            push_key(reading, track, time + span * share, out, width);
        }
    }
}

/* -------------------------------------------------------------- the nodes */

static mat4 node_local(const fx_import_node *node)
{
    return mat4_from_trs(v3_load(node->translation), (quat){ node->rotation[0], node->rotation[1], node->rotation[2], node->rotation[3] }, v3_load(node->scale));
}

static int32_t joint_index(const fx_import_skin *skin, uint32_t node)
{
    for (uint32_t joint = 0; joint < skin->joint_count; joint++)
        if (skin->joints[joint] == node) return (int32_t)joint;
    return FX_IMPORT_NONE;
}

/* The node a skin's skeleton is on: the one its first top bone hangs from. */
static int32_t skeleton_node(const fx_import_scene *scene, const fx_import_skin *skin)
{
    for (uint32_t joint = 0; joint < skin->joint_count; joint++) {
        int32_t up = scene->nodes[skin->joints[joint]].parent;
        bool top = true;
        for (uint32_t steps = 0; up >= 0 && steps <= scene->node_count; steps++, up = scene->nodes[up].parent)
            if (joint_index(skin, (uint32_t)up) >= 0) {
                top = false;
                break;
            }
        if (top) return scene->nodes[skin->joints[joint]].parent;
    }
    return FX_IMPORT_NONE;
}

static void prepare_nodes(clip_reading *reading)
{
    import_context *context = reading->context;
    const fx_import_scene *scene = reading->scene;
    uint32_t count = scene->node_count;
    reading->bone_skin = SCRATCH_ARRAY(context, int32_t, count + 1);
    for (uint32_t node = 0; node < count; node++) reading->bone_skin[node] = FX_IMPORT_NONE;
    for (uint32_t skin = scene->skin_count; skin > 0; skin--)
        for (uint32_t joint = 0; joint < scene->skins[skin - 1].joint_count; joint++) {
            uint32_t node = scene->skins[skin - 1].joints[joint];
            if (node < count) reading->bone_skin[node] = (int32_t)(skin - 1);
        }
    reading->skeleton_of = SCRATCH_ARRAY(context, int32_t, scene->skin_count + 1);
    for (uint32_t skin = 0; skin < scene->skin_count; skin++) reading->skeleton_of[skin] = skeleton_node(scene, &scene->skins[skin]);

    /* Each node's path, its entity's ancestors' names first. */
    reading->paths = SCRATCH_ARRAY(context, const char *, count + 1);
    const char **names = SCRATCH_ARRAY(context, const char *, count + 2);
    for (uint32_t node = 0; node < count; node++) {
        uint32_t depth = 0;
        size_t length = 0;
        for (int32_t at = (int32_t)node; at >= 0 && depth <= count;) {
            names[depth++] = scene->nodes[at].name != NULL ? scene->nodes[at].name : "";
            length += strlen(names[depth - 1]) + 1;
            at = reading->bone_skin[at] >= 0 ? reading->skeleton_of[reading->bone_skin[at]] : scene->nodes[at].parent;
        }
        char *path = import_scratch(context, length + 1), *out = path;
        for (uint32_t at = depth; at > 0; at--) {
            size_t part = strlen(names[at - 1]);
            memcpy(out, names[at - 1], part);
            out += part;
            if (at > 1) *out++ = '/';
        }
        *out = 0;
        reading->paths[node] = path;
    }

    /* Each node's turn and place at rest in the model. */
    reading->rest_turns = SCRATCH_ARRAY(context, quat, count + 1);
    reading->rest_places = SCRATCH_ARRAY(context, mat4, count + 1);
    for (uint32_t node = 0; node < count; node++) {
        const fx_import_node *held = &scene->nodes[node];
        quat turn = { held->rotation[0], held->rotation[1], held->rotation[2], held->rotation[3] };
        mat4 place = node_local(held);
        int32_t up = held->parent;
        for (uint32_t steps = 0; up >= 0 && steps <= count; steps++, up = scene->nodes[up].parent) {
            const fx_import_node *above = &scene->nodes[up];
            turn = quat_mul((quat){ above->rotation[0], above->rotation[1], above->rotation[2], above->rotation[3] }, turn);
            place = mat4_mul(node_local(above), place);
        }
        reading->rest_turns[node] = quat_norm(turn);
        reading->rest_places[node] = place;
    }
}

/* -------------------------------------------------------- sampling a clip */

static quat slerp(quat from, quat to, float share)
{
    float cosine = from.x * to.x + from.y * to.y + from.z * to.z + from.w * to.w;
    if (cosine < 0) to = (quat){ -to.x, -to.y, -to.z, -to.w }, cosine = -cosine;
    float first = 1 - share, second = share;
    if (cosine < 0.9995f) {
        float angle = acosf(cosine), sine = sinf(angle);
        first = sinf((1 - share) * angle) / sine;
        second = sinf(share * angle) / sine;
    }
    return quat_norm((quat){ from.x * first + to.x * second, from.y * first + to.y * second, from.z * first + to.z * second, from.w * first + to.w * second });
}

/* What a channel says `time` seconds in, as glTF reads it. */
static void sample_channel(const fx_import_channel *channel, float time, float *out)
{
    uint32_t width = channel->width, per_key = channel->interpolation == FX_IMPORT_CUBIC ? 3 : 1;
    uint32_t value_at = channel->interpolation == FX_IMPORT_CUBIC ? width : 0;
    out[0] = out[1] = out[2] = 0, out[3] = 1;
    if (channel->key_count == 0) return;
    uint32_t after = 0;
    while (after < channel->key_count && channel->times[after] <= time) after++;
    if (after == 0 || after >= channel->key_count) {
        uint32_t key = after == 0 ? 0 : channel->key_count - 1;
        memcpy(out, channel->values + (size_t)key * per_key * width + value_at, sizeof(float) * width);
        return;
    }
    uint32_t before = after - 1;
    const float *here = channel->values + (size_t)before * per_key * width, *next = channel->values + (size_t)after * per_key * width;
    float span = channel->times[after] - channel->times[before];
    float share = span > 0 ? (time - channel->times[before]) / span : 1;
    if (channel->interpolation == FX_IMPORT_STEP) {
        memcpy(out, here, sizeof(float) * width);
    } else if (channel->interpolation == FX_IMPORT_LINEAR) {
        if (channel->path == FX_IMPORT_PATH_ROTATION) {
            quat turn = slerp(quat_norm((quat){ here[0], here[1], here[2], here[3] }), quat_norm((quat){ next[0], next[1], next[2], next[3] }), share);
            out[0] = turn.x, out[1] = turn.y, out[2] = turn.z, out[3] = turn.w;
        } else {
            for (uint32_t part = 0; part < width; part++) out[part] = here[part] + (next[part] - here[part]) * share;
        }
    } else {
        float share2 = share * share, share3 = share2 * share;
        for (uint32_t part = 0; part < width; part++)
            out[part] = (2 * share3 - 3 * share2 + 1) * here[width + part] + span * (share3 - 2 * share2 + share) * here[2 * width + part] +
                        (-2 * share3 + 3 * share2) * next[width + part] + span * (share3 - share2) * next[part];
        if (channel->path == FX_IMPORT_PATH_ROTATION) {
            quat turn = quat_norm((quat){ out[0], out[1], out[2], out[3] });
            out[0] = turn.x, out[1] = turn.y, out[2] = turn.z, out[3] = turn.w;
        }
    }
}

/* A node's local matrix `time` seconds into the clip: its own where nothing moves it. */
static mat4 node_at(const fx_import_scene *scene, const fx_import_animation *clip, uint32_t node, float time)
{
    const fx_import_node *held = &scene->nodes[node];
    vec3 translation = v3_load(held->translation), scale = v3_load(held->scale);
    quat rotation = { held->rotation[0], held->rotation[1], held->rotation[2], held->rotation[3] };
    for (uint32_t at = 0; at < clip->channel_count; at++) {
        const fx_import_channel *channel = &clip->channels[at];
        if (channel->node != node || channel->path == FX_IMPORT_PATH_WEIGHTS) continue;
        float value[4];
        sample_channel(channel, time, value);
        if (channel->path == FX_IMPORT_PATH_TRANSLATION) translation = v3_load(value);
        else if (channel->path == FX_IMPORT_PATH_ROTATION) rotation = quat_norm((quat){ value[0], value[1], value[2], value[3] });
        else scale = v3_load(value);
    }
    return mat4_from_trs(translation, rotation, scale);
}

/* The nodes between a bone and the bone - or skeleton - its place is from,
 * the nearest the top first. How many. */
static uint32_t between_bones(const clip_reading *reading, uint32_t joint, uint32_t *into)
{
    const fx_import_scene *scene = reading->scene;
    int32_t skin = reading->bone_skin[joint];
    const fx_import_skin *held = &scene->skins[skin];
    int32_t owner = reading->skeleton_of[skin];
    uint32_t count = 0;
    for (int32_t up = scene->nodes[joint].parent; up >= 0 && count <= scene->node_count; up = scene->nodes[up].parent) {
        if (joint_index(held, (uint32_t)up) >= 0 || up == owner) break;
        into[count++] = (uint32_t)up;
    }
    for (uint32_t at = 0; at < count / 2; at++) {
        uint32_t swap = into[at];
        into[at] = into[count - 1 - at];
        into[count - 1 - at] = swap;
    }
    return count;
}

static int by_time(const void *first, const void *second)
{
    float a = *(const float *)first, b = *(const float *)second;
    return a < b ? -1 : a > b ? 1 : 0;
}

/* A bone's place from its parent bone through `nodes` each time the clip
 * moves it or them, and thirty times a second between: three tracks. */
static void bake_bone(clip_reading *reading, const fx_import_animation *clip, uint32_t joint, const uint32_t *nodes, uint32_t node_count)
{
    import_context *context = reading->context;
    list times = { 0 };
    for (uint32_t at = 0; at < clip->channel_count; at++) {
        const fx_import_channel *channel = &clip->channels[at];
        if (channel->path == FX_IMPORT_PATH_WEIGHTS) continue;
        bool moved = channel->node == joint;
        for (uint32_t node = 0; node < node_count && !moved; node++) moved = channel->node == nodes[node];
        if (!moved) continue;
        for (uint32_t key = 0; key < channel->key_count; key++) *LIST_PUSH(context->scratch, &times, float) = channel->times[key];
    }
    if (times.count == 0) return;
    qsort(times.items, times.count, sizeof(float), by_time);
    float first = LIST_AT(times, float)[0], last = LIST_AT(times, float)[times.count - 1];
    uint32_t steps = (uint32_t)ceilf((last - first) * SAMPLES_PER_SECOND);
    for (uint32_t step = 1; step < steps; step++) *LIST_PUSH(context->scratch, &times, float) = first + (last - first) * (float)step / (float)steps;
    qsort(times.items, times.count, sizeof(float), by_time);
    const char *target = reading->skeleton_of[reading->bone_skin[joint]] >= 0 ? reading->paths[reading->skeleton_of[reading->bone_skin[joint]]] : "";
    const char *name = reading->scene->nodes[joint].name;
    /* All three made before any is held: making one may move the others. */
    track_of(reading, KIND_BONE, target, name, "position", VALUE_VEC3);
    track_of(reading, KIND_BONE, target, name, "rotation", VALUE_QUAT);
    clip_track *scale = track_of(reading, KIND_BONE, target, name, "scale", VALUE_VEC3);
    clip_track *position = track_of(reading, KIND_BONE, target, name, "position", VALUE_VEC3);
    clip_track *rotation = track_of(reading, KIND_BONE, target, name, "rotation", VALUE_QUAT);
    float previous = -1e30f;
    for (uint32_t at = 0; at < times.count; at++) {
        float time = LIST_AT(times, float)[at];
        if (time - previous < SAME_TIME) continue;
        previous = time;
        mat4 place = mat4_identity();
        for (uint32_t node = 0; node < node_count; node++) place = mat4_mul(place, node_at(reading->scene, clip, nodes[node], time));
        place = mat4_mul(place, node_at(reading->scene, clip, joint, time));
        vec3 translation, size;
        quat turn;
        mat4_decompose(place, &translation, &turn, &size);
        float turn_values[4] = { turn.x, turn.y, turn.z, turn.w };
        push_key(reading, position, time, &translation.x, 3);
        push_key(reading, rotation, time, turn_values, 4);
        push_key(reading, scale, time, &size.x, 3);
    }
}

/* --------------------------------------------------------- a person's */

static int32_t person_bone_of(const clip_reading *reading, uint32_t node)
{
    if (reading->person == NULL) return FX_IMPORT_NONE;
    for (uint32_t bone = 0; bone < FX_HUMAN_BONE_COUNT; bone++)
        if (reading->person[bone] == (int32_t)node) return (int32_t)bone;
    return FX_IMPORT_NONE;
}

static quat quat_conj(quat value) { return (quat){ -value.x, -value.y, -value.z, value.w }; }

/* A channel as a person's track, where it moves one of the person's bones
 * - its turn, or the hips' place - or a .vrma's expression or look:
 * whether it was one. Whatever else it moves of them is passed over. */
static bool person_track(clip_reading *reading, const fx_import_channel *channel)
{
    const fx_import_scene *scene = reading->scene;
    uint32_t node = channel->node;
    int32_t bone = person_bone_of(reading, node);
    if (bone >= 0) {
        if (channel->path == FX_IMPORT_PATH_ROTATION) {
            clip_track *track = track_of(reading, KIND_HUMANOID, "", human_bone_names[bone], "rotation", VALUE_QUAT);
            keys_of(reading, channel, track);
            int32_t parent = scene->nodes[node].parent;
            quat parent_rest = parent >= 0 ? reading->rest_turns[parent] : (quat){ 0, 0, 0, 1 };
            quat rest = reading->rest_turns[node];
            clip_key *keys = LIST_AT(track->keys, clip_key);
            for (uint32_t at = 0; at < track->keys.count; at++) {
                quat local = { keys[at].value[0], keys[at].value[1], keys[at].value[2], keys[at].value[3] };
                /* Its turn in the model, from rest, in the person's space. */
                quat in_model = quat_mul(quat_mul(parent_rest, local), quat_conj(rest));
                quat turned = quat_norm(quat_mul(quat_mul(quat_conj(reading->facing), in_model), reading->facing));
                keys[at].value[0] = turned.x, keys[at].value[1] = turned.y, keys[at].value[2] = turned.z, keys[at].value[3] = turned.w;
            }
        } else if (channel->path == FX_IMPORT_PATH_TRANSLATION && bone == FX_HUMAN_HIPS) {
            clip_track *track = track_of(reading, KIND_HUMANOID, "", human_bone_names[bone], "position", VALUE_VEC3);
            keys_of(reading, channel, track);
            int32_t parent = scene->nodes[node].parent;
            mat4 parent_place = parent >= 0 ? reading->rest_places[parent] : mat4_identity();
            vec3 at_rest = v3(reading->rest_places[node].m[12], reading->rest_places[node].m[13], reading->rest_places[node].m[14]);
            /* A person's places are in hips' heights. */
            float height = at_rest.y > 0.01f ? at_rest.y : 1;
            clip_key *keys = LIST_AT(track->keys, clip_key);
            for (uint32_t at = 0; at < track->keys.count; at++) {
                vec3 placed = quat_rotate(quat_conj(reading->facing), mat4_point(parent_place, v3_load(keys[at].value)));
                v3_store(v3_scale(placed, 1 / height), keys[at].value);
            }
        }
        return true;
    }
    const fx_import_motion *motion = reading->motion;
    if (motion == NULL) return false;
    for (uint32_t at = 0; at < motion->expression_count; at++) {
        if (motion->expressions[at].node != node) continue;
        /* Its weight is how far its node is moved along x. */
        if (channel->path != FX_IMPORT_PATH_TRANSLATION) return true;
        clip_track *track = track_of(reading, KIND_EXPRESSION, "", motion->expressions[at].name, "weight", VALUE_NUMBER);
        keys_of(reading, channel, track);
        clip_key *keys = LIST_AT(track->keys, clip_key);
        for (uint32_t key = 0; key < track->keys.count; key++) keys[key].value[0] = clampf(keys[key].value[0], 0, 1);
        return true;
    }
    if (motion->look_at >= 0 && (uint32_t)motion->look_at == node) {
        /* Where it looks is the way its node's own turn turns +Z. */
        if (channel->path != FX_IMPORT_PATH_ROTATION) return true;
        track_of(reading, KIND_NODE, "", "", "LookAt3D.yaw", VALUE_NUMBER);
        clip_track *pitch = track_of(reading, KIND_NODE, "", "", "LookAt3D.pitch", VALUE_NUMBER);
        /* Making one may have moved the other: found again. */
        clip_track *yaw = track_of(reading, KIND_NODE, "", "", "LookAt3D.yaw", VALUE_NUMBER);
        keys_of(reading, channel, yaw);
        keys_of(reading, channel, pitch);
        clip_key *lefts = LIST_AT(yaw->keys, clip_key), *ups = LIST_AT(pitch->keys, clip_key);
        for (uint32_t key = 0; key < yaw->keys.count; key++) {
            vec3 way = quat_rotate(quat_norm((quat){ lefts[key].value[0], lefts[key].value[1], lefts[key].value[2], lefts[key].value[3] }), v3(0, 0, 1));
            float degrees = 180.0f / PI_F;
            lefts[key].value[0] = atan2f(way.x, way.z) * degrees;
            ups[key].value[0] = atan2f(way.y, sqrtf(way.x * way.x + way.z * way.z)) * degrees;
        }
        return true;
    }
    return false;
}

/* ------------------------------------------------------------- thinning */

static float key_apart(const clip_track *track, const float *first, const float *second)
{
    uint32_t width = track->value_kind == VALUE_QUAT ? 4 : track->value_kind == VALUE_VEC3 ? 3 : 1;
    float most = 0, flipped = 0;
    for (uint32_t part = 0; part < width; part++) {
        most = maxf(most, fabsf(first[part] - second[part]));
        flipped = maxf(flipped, fabsf(first[part] + second[part]));
    }
    /* A turn and its negative are one turn. */
    return track->value_kind == VALUE_QUAT ? minf(most, flipped) : most;
}

static void key_lerp(const clip_track *track, const float *from, const float *to, float share, float *out)
{
    if (track->value_kind == VALUE_QUAT) {
        quat turn = slerp((quat){ from[0], from[1], from[2], from[3] }, (quat){ to[0], to[1], to[2], to[3] }, share);
        out[0] = turn.x, out[1] = turn.y, out[2] = turn.z, out[3] = turn.w;
        return;
    }
    for (uint32_t part = 0; part < 3; part++) out[part] = from[part] + (to[part] - from[part]) * share;
}

/* The keys a straight way between their neighbours gives to within
 * THIN_TOLERANCE left out, and one key left of a track that never moves:
 * a key a frame, as a model's file samples it, made fit to edit. */
static void thin_track(clip_track *track)
{
    clip_key *keys = LIST_AT(track->keys, clip_key);
    uint32_t count = track->keys.count;
    if (count < 2) return;
    bool still = true;
    for (uint32_t at = 1; at < count && still; at++) still = key_apart(track, keys[0].value, keys[at].value) <= THIN_TOLERANCE;
    if (still) {
        track->keys.count = 1;
        return;
    }
    if (track->discrete) return;
    uint32_t kept = 1, anchor = 0;
    for (uint32_t at = 2; at < count; at++) {
        /* Whether everything since the anchor lies on the way to this one. */
        bool straight = true;
        for (uint32_t between = anchor + 1; between < at && straight; between++) {
            float share = (keys[between].time - keys[anchor].time) / (keys[at].time - keys[anchor].time);
            float on_way[4];
            key_lerp(track, keys[anchor].value, keys[at].value, share, on_way);
            straight = key_apart(track, on_way, keys[between].value) <= THIN_TOLERANCE;
        }
        if (straight) continue;
        anchor = at - 1;
        keys[kept++] = keys[anchor];
    }
    clip_key last = keys[count - 1];
    keys[kept++] = last;
    track->keys.count = kept;
    if (kept == 2 && key_apart(track, keys[0].value, last.value) <= THIN_TOLERANCE) track->keys.count = 1;
}

/* --------------------------------------------------------------- a clip */

static bool ends_with_loop(const char *name)
{
    size_t length = strlen(name), suffix = strlen(LOOP_SUFFIX);
    if (length < suffix) return false;
    for (size_t at = 0; at < suffix; at++)
        if (tolower((unsigned char)name[length - suffix + at]) != LOOP_SUFFIX[at]) return false;
    return true;
}

/* A name no longer than `limit` bytes, cut where a letter starts. */
static size_t cut_length(const char *name, size_t limit)
{
    size_t length = strlen(name);
    if (length <= limit) return length;
    size_t end = limit;
    while (end > 0 && ((unsigned char)name[end] & 0xC0) == 0x80) end--;
    return end;
}

static void write_value(text_builder *text, const clip_track *track, const float *value)
{
    if (track->value_kind == VALUE_NUMBER) {
        put_number(text, value[0]);
    } else if (track->value_kind == VALUE_VEC3) {
        text_put(text, "[");
        for (uint32_t part = 0; part < 3; part++) {
            if (part > 0) text_put(text, ",");
            put_number(text, value[part]);
        }
        text_put(text, "]");
    } else {
        static const char *const names[4] = { "{\"x\":", ",\"y\":", ",\"z\":", ",\"w\":" };
        for (uint32_t part = 0; part < 4; part++) {
            text_put(text, names[part]);
            put_number(text, value[part]);
        }
        text_put(text, "}");
    }
}

static void write_track(text_builder *text, const clip_track *track)
{
    static const char *const kinds[] = { NULL, "bone", "morph", "humanoid", "expression" };
    text_put(text, "{\"target\":");
    text_string(text, track->target);
    if (kinds[track->kind] != NULL) {
        text_put(text, ",\"");
        text_put(text, kinds[track->kind]);
        text_put(text, "\":");
        text_string(text, track->name);
    }
    text_put(text, ",\"property\":");
    text_string(text, track->property);
    if (track->discrete) text_put(text, ",\"update\":\"discrete\"");
    text_put(text, ",\"keys\":[");
    const clip_key *keys = LIST_AT(track->keys, clip_key);
    for (uint32_t at = 0; at < track->keys.count; at++) {
        text_put(text, at > 0 ? ",{\"time\":" : "{\"time\":");
        put_number(text, keys[at].time);
        text_put(text, ",\"value\":");
        write_value(text, track, keys[at].value);
        text_put(text, "}");
    }
    text_put(text, "]}");
}

static void read_clip(clip_reading *reading, const fx_import_animation *clip, uint32_t *between)
{
    const fx_import_scene *scene = reading->scene;
    reading->tracks.count = 0;
    for (uint32_t at = 0; at < clip->channel_count; at++) {
        const fx_import_channel *channel = &clip->channels[at];
        if (channel->node >= scene->node_count || channel->key_count == 0) continue;
        if (reading->person != NULL) {
            if (person_track(reading, channel)) continue;
            /* A .vrma moves nothing else. */
            if (reading->motion != NULL) continue;
        }
        uint32_t node = channel->node;
        if (channel->path == FX_IMPORT_PATH_WEIGHTS) {
            /* A morph's weight, of the mesh the node's entity draws. */
            int32_t mesh = scene->nodes[node].mesh;
            if (reading->bone_skin[node] >= 0 || mesh < 0 || channel->morph >= scene->meshes[mesh].morph_count) continue;
            clip_track *track = track_of(reading, KIND_MORPH, reading->paths[node], scene->meshes[mesh].morphs[channel->morph].name, "weight", VALUE_NUMBER);
            keys_of(reading, channel, track);
            continue;
        }
        static const char *const bone_parts[3] = { "position", "rotation", "scale" };
        static const char *const node_parts[3] = { "Transform3D.position", "Transform3D.rotation", "Transform3D.scale" };
        uint32_t value_kind = channel->path == FX_IMPORT_PATH_ROTATION ? VALUE_QUAT : VALUE_VEC3;
        clip_track *track;
        if (reading->bone_skin[node] >= 0) {
            /* A bone under nodes that are no bones is baked, below, with theirs. */
            if (between_bones(reading, node, between) > 0) continue;
            int32_t skeleton = reading->skeleton_of[reading->bone_skin[node]];
            track = track_of(reading, KIND_BONE, skeleton >= 0 ? reading->paths[skeleton] : "", scene->nodes[node].name, bone_parts[channel->path], value_kind);
        } else {
            track = track_of(reading, KIND_NODE, reading->paths[node], "", node_parts[channel->path], value_kind);
        }
        keys_of(reading, channel, track);
    }
    if (reading->motion != NULL) return;
    for (uint32_t skin = 0; skin < scene->skin_count; skin++)
        for (uint32_t joint = 0; joint < scene->skins[skin].joint_count; joint++) {
            uint32_t node = scene->skins[skin].joints[joint];
            if (node >= scene->node_count || reading->bone_skin[node] != (int32_t)skin || person_bone_of(reading, node) >= 0) continue;
            uint32_t count = between_bones(reading, node, between);
            if (count == 0) continue;
            bool moves = false;
            for (uint32_t at = 0; at < clip->channel_count && !moves; at++) {
                const fx_import_channel *channel = &clip->channels[at];
                if (channel->path == FX_IMPORT_PATH_WEIGHTS) continue;
                moves = channel->node == node;
                for (uint32_t other = 0; other < count && !moves; other++) moves = channel->node == between[other];
            }
            if (moves) bake_bone(reading, clip, node, between, count);
        }
}

static void write_library(import_context *context, const fx_import_scene *scene, const int32_t *human_bones, uint32_t flags, text_builder *text)
{
    clip_reading reading;
    memset(&reading, 0, sizeof reading);
    reading.context = context;
    reading.scene = scene;
    reading.facing = (quat){ 0, 0, 0, 1 };
    reading.motion = scene->motion;
    if (scene->motion != NULL) {
        reading.person = scene->motion->human_bones;
    } else if (flags & FX_IMPORT_CLIPS_HUMANOID) {
        if (human_bones != NULL) reading.person = human_bones;
        else if (scene->avatar != NULL) reading.person = scene->avatar->human_bones;
        if (scene->avatar != NULL && scene->avatar->front[2] < 0) reading.facing = (quat){ 0, 1, 0, 0 };
        if (reading.person == NULL) import_note(context, "its animations were asked for as a person's, and it is no person: they are read as they are");
    }
    prepare_nodes(&reading);
    uint32_t *between = SCRATCH_ARRAY(context, uint32_t, scene->node_count + 1);
    const char **names = SCRATCH_ARRAY(context, const char *, scene->animation_count + 1);

    text_put(text, "{\"fluxion_animation\":");
    put_number(text, LIBRARY_VERSION);
    text_put(text, ",\"animations\":[");
    for (uint32_t index = 0; index < scene->animation_count; index++) {
        const fx_import_animation *clip = &scene->animations[index];
        const char *given = clip->name != NULL && clip->name[0] != 0 ? clip->name : "animation";
        /* Cut to what a player holds, and made unlike the others. */
        char *name = arena_text(context->scratch, given, cut_length(given, NAME_LIMIT));
        bool taken = false;
        for (uint32_t other = 0; other < index && !taken; other++) taken = strcmp(names[other], name) == 0;
        if (taken) {
            char *shorter = arena_text(context->scratch, given, cut_length(given, NAME_LIMIT - 8));
            name = arena_format(context->scratch, "%s %u", shorter, index);
        }
        names[index] = name;
        read_clip(&reading, clip, between);
        if (index > 0) text_put(text, ",");
        text_put(text, "{\"name\":");
        text_string(text, name);
        text_put(text, ",\"length\":");
        put_number(text, clip->duration);
        if ((flags & FX_IMPORT_CLIPS_LOOP) || ends_with_loop(name)) text_put(text, ",\"loop\":\"repeat\"");
        text_put(text, ",\"tracks\":[");
        clip_track *tracks = LIST_AT(reading.tracks, clip_track);
        if (flags & FX_IMPORT_CLIPS_THIN)
            for (uint32_t at = 0; at < reading.tracks.count; at++) thin_track(&tracks[at]);
        for (uint32_t at = 0; at < reading.tracks.count; at++) {
            if (at > 0) text_put(text, ",");
            write_track(text, &tracks[at]);
        }
        text_put(text, "]}");
    }
    text_put(text, "]}");
}

fx_import_status fx_import_clips(fx_import_scene *scene, uint32_t flags, const int32_t *human_bones, const char **json, size_t *length)
{
    if (scene == NULL || json == NULL) return FX_IMPORT_INVALID_ARGUMENT;
    *json = NULL;
    if (length != NULL) *length = 0;
    import_scene *held = (import_scene *)scene;
    arena scratch = { 0 };
    import_context context;
    context.keep = &held->memory;
    context.scratch = &scratch;
    context.scene = held;
    int failed = setjmp(context.jump);
    if (failed != 0) {
        arena_free(&scratch);
        return (fx_import_status)failed;
    }
    text_builder text = { &context, NULL, 0, 0 };
    write_library(&context, scene, human_bones, flags, &text);
    char *kept = arena_text(context.keep, text.bytes, text.length);
    if (kept == NULL) import_fail(&context, FX_IMPORT_OUT_OF_MEMORY);
    *json = kept;
    if (length != NULL) *length = text.length;
    arena_free(&scratch);
    return FX_IMPORT_OK;
}
