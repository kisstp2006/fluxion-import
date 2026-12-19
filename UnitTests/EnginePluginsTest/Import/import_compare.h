/* SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef FLUXION_IMPORT_COMPARE_H
#define FLUXION_IMPORT_COMPARE_H

/* What the tests and the bench set beside another importer's:
 * - a model's summary, a fact a line, as the Zig engine's bench writes it;
 * - an FBX scene beside the glTF Blender wrote of the same file, in the
 *   scene's space: each mesh's places and area, each bone's place at bind,
 *   each morph's moves, and where each node is as each clip plays. */

#include <float.h>
#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fluxion_import.h"

/* How near two places in metres, and two areas in square metres, count as one. */
#define COMPARE_PLACE 2e-3f
#define COMPARE_AREA 1e-3f
/* How many times through a clip it is sampled. */
#define COMPARE_SAMPLES 5u

/* ---------------------------------------------------------------- summary */

FX_MAYBE_UNUSED static void compare_summary(const fx_import_scene *scene, FILE *out)
{
    fprintf(out, "nodes %u\n", scene->node_count);
    for (uint32_t at = 0; at < scene->mesh_count; at++) {
        const fx_import_mesh *mesh = &scene->meshes[at];
        fprintf(out, "mesh %u %s triangles %u vertices %u surfaces %u morphs %u\n", at, mesh->name, mesh->index_count / 3, mesh->vertex_count,
                mesh->surface_count, mesh->morph_count);
        for (uint32_t morph = 0; morph < mesh->morph_count; morph++) fprintf(out, "morph %u %u %s\n", at, morph, mesh->morphs[morph].name);
    }
    for (uint32_t at = 0; at < scene->material_count; at++) fprintf(out, "material %u %s\n", at, scene->materials[at].name);
    for (uint32_t at = 0; at < scene->skin_count; at++) {
        const fx_import_skin *skin = &scene->skins[at];
        fprintf(out, "skin %u joints %u\n", at, skin->joint_count);
        for (uint32_t joint = 0; joint < skin->joint_count; joint++) fprintf(out, "joint %u %u %s\n", at, joint, scene->nodes[skin->joints[joint]].name);
    }
    for (uint32_t at = 0; at < scene->animation_count; at++) {
        const fx_import_animation *clip = &scene->animations[at];
        uint32_t moved = 0;
        for (uint32_t channel = 0; channel < clip->channel_count; channel++) {
            bool before = false;
            for (uint32_t other = 0; other < channel && !before; other++) before = clip->channels[other].node == clip->channels[channel].node;
            moved += !before;
        }
        fprintf(out, "animation %u %s nodes %u\n", at, clip->name, moved);
    }
    const fx_import_avatar *avatar = scene->avatar;
    if (avatar == NULL) return;
    for (uint32_t bone = 0; bone < FX_HUMAN_BONE_COUNT; bone++)
        if (avatar->human_bones[bone] >= 0) fprintf(out, "human %s %s\n", fx_import_human_bone_name(bone), scene->nodes[avatar->human_bones[bone]].name);
    for (uint32_t at = 0; at < avatar->expression_count; at++) fprintf(out, "expression %u %s\n", at, avatar->expressions[at].name);
    fprintf(out, "springs %u\n", avatar->spring_count);
}

/* ------------------------------------------------------------ matrices */

typedef struct compare_matrix { float m[16]; } compare_matrix;

static compare_matrix compare_mul(compare_matrix first, compare_matrix second)
{
    compare_matrix out;
    for (int column = 0; column < 4; column++)
        for (int row = 0; row < 4; row++) {
            float sum = 0;
            for (int at = 0; at < 4; at++) sum += first.m[at * 4 + row] * second.m[column * 4 + at];
            out.m[column * 4 + row] = sum;
        }
    return out;
}

static compare_matrix compare_trs(const float *translation, const float *rotation, const float *scale)
{
    float x = rotation[0], y = rotation[1], z = rotation[2], w = rotation[3];
    compare_matrix out = { { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 0, 2 * (x * y - z * w), 1 - 2 * (x * x + z * z),
                             2 * (y * z + x * w), 0, 2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y), 0, translation[0],
                             translation[1], translation[2], 1 } };
    for (int column = 0; column < 3; column++)
        for (int row = 0; row < 3; row++) out.m[column * 4 + row] *= scale[column];
    return out;
}

static void compare_point(const compare_matrix *matrix, const float *point, float *out)
{
    for (int row = 0; row < 3; row++)
        out[row] = matrix->m[row] * point[0] + matrix->m[4 + row] * point[1] + matrix->m[8 + row] * point[2] + matrix->m[12 + row];
}

/* A channel's value at `time`, linearly between keys (a cubic's value keys only). */
static void compare_sample(const fx_import_channel *channel, float time, float *out)
{
    uint32_t width = channel->width, stride = channel->interpolation == FX_IMPORT_CUBIC ? width * 3 : width;
    uint32_t offset = channel->interpolation == FX_IMPORT_CUBIC ? width : 0;
    uint32_t after = 0;
    while (after < channel->key_count && channel->times[after] <= time) after++;
    if (after == 0 || after >= channel->key_count || channel->interpolation == FX_IMPORT_STEP) {
        uint32_t key = after == 0 ? 0 : after - 1;
        memcpy(out, channel->values + key * stride + offset, sizeof(float) * width);
        return;
    }
    float span = channel->times[after] - channel->times[after - 1];
    float share = span > 0 ? (time - channel->times[after - 1]) / span : 0;
    const float *from = channel->values + (after - 1) * stride + offset, *to = channel->values + after * stride + offset;
    float sign = 1;
    if (channel->path == FX_IMPORT_PATH_ROTATION && from[0] * to[0] + from[1] * to[1] + from[2] * to[2] + from[3] * to[3] < 0) sign = -1;
    for (uint32_t part = 0; part < width; part++) out[part] = from[part] + (to[part] * sign - from[part]) * share;
    if (channel->path == FX_IMPORT_PATH_ROTATION) {
        float length = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
        for (uint32_t part = 0; part < 4; part++) out[part] /= length > 0 ? length : 1;
    }
}

/* Each node's place in the scene, posed by `clip` at `time`, or at rest. */
static void compare_world(const fx_import_scene *scene, const fx_import_animation *clip, float time, compare_matrix *world)
{
    for (uint32_t node = 0; node < scene->node_count; node++) {
        const fx_import_node *held = &scene->nodes[node];
        float translation[3], rotation[4], scale[3];
        memcpy(translation, held->translation, sizeof translation);
        memcpy(rotation, held->rotation, sizeof rotation);
        memcpy(scale, held->scale, sizeof scale);
        for (uint32_t at = 0; clip != NULL && at < clip->channel_count; at++) {
            const fx_import_channel *channel = &clip->channels[at];
            if (channel->node != node) continue;
            if (channel->path == FX_IMPORT_PATH_TRANSLATION) compare_sample(channel, time, translation);
            else if (channel->path == FX_IMPORT_PATH_ROTATION) compare_sample(channel, time, rotation);
            else if (channel->path == FX_IMPORT_PATH_SCALE) compare_sample(channel, time, scale);
        }
        world[node] = compare_trs(translation, rotation, scale);
    }
    /* Parents first: done in as many passes as the tree is deep. */
    uint8_t *done = calloc(scene->node_count + 1, 1);
    for (uint32_t pass = 0; pass < scene->node_count; pass++) {
        bool any = false;
        for (uint32_t node = 0; node < scene->node_count; node++) {
            int32_t parent = scene->nodes[node].parent;
            if (done[node] || (parent >= 0 && !done[parent])) continue;
            if (parent >= 0) world[node] = compare_mul(world[parent], world[node]);
            done[node] = 1;
            any = true;
        }
        if (!any) break;
    }
    free(done);
}

static int32_t compare_node_named(const fx_import_scene *scene, const char *name)
{
    for (uint32_t node = 0; node < scene->node_count; node++)
        if (strcmp(scene->nodes[node].name, name) == 0) return (int32_t)node;
    return -1;
}

static int32_t compare_mesh_node(const fx_import_scene *scene, uint32_t mesh)
{
    for (uint32_t node = 0; node < scene->node_count; node++)
        if (scene->nodes[node].mesh == (int32_t)mesh) return (int32_t)node;
    return -1;
}

/* A clip's name past its "Armature|", which Blender's FBX writer puts first. */
static const char *compare_clip_name(const char *name)
{
    const char *bar = strrchr(name, '|');
    return bar != NULL ? bar + 1 : name;
}

/* ------------------------------------------------------------ meshes */

typedef struct compare_mesh_facts {
    float low[3], high[3];
    double area;
    uint32_t triangles;
} compare_mesh_facts;

static compare_mesh_facts compare_mesh(const fx_import_scene *scene, uint32_t index, const compare_matrix *world)
{
    compare_mesh_facts out;
    memset(&out, 0, sizeof out);
    for (int axis = 0; axis < 3; axis++) out.low[axis] = FLT_MAX, out.high[axis] = -FLT_MAX;
    const fx_import_mesh *mesh = &scene->meshes[index];
    int32_t node = compare_mesh_node(scene, index);
    compare_matrix place = node >= 0 ? world[node] : compare_trs((float[3]){ 0, 0, 0 }, (float[4]){ 0, 0, 0, 1 }, (float[3]){ 1, 1, 1 });
    out.triangles = mesh->index_count / 3;
    for (uint32_t triangle = 0; triangle < out.triangles; triangle++) {
        float corners[3][3];
        for (int corner = 0; corner < 3; corner++) {
            compare_point(&place, mesh->positions + mesh->indices[triangle * 3 + corner] * 3, corners[corner]);
            for (int axis = 0; axis < 3; axis++) {
                out.low[axis] = fminf(out.low[axis], corners[corner][axis]);
                out.high[axis] = fmaxf(out.high[axis], corners[corner][axis]);
            }
        }
        double first[3], second[3];
        for (int axis = 0; axis < 3; axis++) first[axis] = corners[1][axis] - corners[0][axis], second[axis] = corners[2][axis] - corners[0][axis];
        double cross[3] = { first[1] * second[2] - first[2] * second[1], first[2] * second[0] - first[0] * second[2], first[0] * second[1] - first[1] * second[0] };
        out.area += 0.5 * sqrt(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
    }
    return out;
}

/* How far a morph moves a vertex at most, as `place` puts its mesh in the scene. */
static float compare_most_moved(const compare_matrix *place, const fx_import_morph *morph)
{
    float origin[3], most = 0;
    compare_point(place, (float[3]){ 0, 0, 0 }, origin);
    for (uint32_t at = 0; at < morph->delta_count; at++) {
        float moved[3];
        compare_point(place, morph->deltas[at].position, moved);
        for (int axis = 0; axis < 3; axis++) moved[axis] -= origin[axis];
        most = fmaxf(most, sqrtf(moved[0] * moved[0] + moved[1] * moved[1] + moved[2] * moved[2]));
    }
    return most;
}

static int32_t compare_mesh_named(const fx_import_scene *scene, const char *name)
{
    for (uint32_t mesh = 0; mesh < scene->mesh_count; mesh++)
        if (strcmp(scene->meshes[mesh].name, name) == 0) return (int32_t)mesh;
    return -1;
}

static bool compare_near(const float *first, const float *second, float tolerance)
{
    for (int axis = 0; axis < 3; axis++)
        if (fabsf(first[axis] - second[axis]) > tolerance) return false;
    return true;
}

/* An FBX's scene beside the glTF of it: how many things differ, each said. */
static int compare_fbx_with_gltf(const fx_import_scene *fbx, const fx_import_scene *gltf, const char *label)
{
    int differences = 0;
    compare_matrix *fbx_world = calloc(fbx->node_count + 1, sizeof(compare_matrix));
    compare_matrix *gltf_world = calloc(gltf->node_count + 1, sizeof(compare_matrix));
    compare_world(fbx, NULL, 0, fbx_world);
    compare_world(gltf, NULL, 0, gltf_world);

    /* Meshes, by name: their triangles, box and area in the scene. */
    for (uint32_t mesh = 0; mesh < gltf->mesh_count; mesh++) {
        const char *name = gltf->meshes[mesh].name;
        int32_t other = compare_mesh_named(fbx, name);
        if (other < 0) {
            fprintf(stderr, "%s: mesh %s is not in the FBX\n", label, name);
            differences++;
            continue;
        }
        compare_mesh_facts want = compare_mesh(gltf, mesh, gltf_world), got = compare_mesh(fbx, (uint32_t)other, fbx_world);
        if (want.triangles != got.triangles) {
            fprintf(stderr, "%s: mesh %s has %u triangles, glTF %u\n", label, name, got.triangles, want.triangles);
            differences++;
        }
        if (!compare_near(want.low, got.low, COMPARE_PLACE) || !compare_near(want.high, got.high, COMPARE_PLACE)) {
            fprintf(stderr, "%s: mesh %s spans (%g %g %g)-(%g %g %g), glTF (%g %g %g)-(%g %g %g)\n", label, name, got.low[0], got.low[1], got.low[2],
                    got.high[0], got.high[1], got.high[2], want.low[0], want.low[1], want.low[2], want.high[0], want.high[1], want.high[2]);
            differences++;
        }
        if (fabs(want.area - got.area) > COMPARE_AREA * (1 + want.area)) {
            fprintf(stderr, "%s: mesh %s has an area of %g, glTF %g\n", label, name, got.area, want.area);
            differences++;
        }
        /* Morphs, by name: how far they move a vertex at most, in the scene -
         * Blender's FBX writer scales and turns a mesh's node where its
         * glTF writer moves the vertices. */
        const fx_import_mesh *want_mesh = &gltf->meshes[mesh], *got_mesh = &fbx->meshes[other];
        int32_t want_node = compare_mesh_node(gltf, mesh), got_node = compare_mesh_node(fbx, (uint32_t)other);
        compare_matrix identity = compare_trs((float[3]){ 0, 0, 0 }, (float[4]){ 0, 0, 0, 1 }, (float[3]){ 1, 1, 1 });
        compare_matrix want_place = want_node >= 0 ? gltf_world[want_node] : identity, got_place = got_node >= 0 ? fbx_world[got_node] : identity;
        for (uint32_t morph = 0; morph < want_mesh->morph_count; morph++) {
            const fx_import_morph *wanted = &want_mesh->morphs[morph];
            const fx_import_morph *found = NULL;
            for (uint32_t at = 0; at < got_mesh->morph_count && found == NULL; at++)
                if (strcmp(got_mesh->morphs[at].name, wanted->name) == 0) found = &got_mesh->morphs[at];
            if (found == NULL) {
                fprintf(stderr, "%s: morph %s of %s is not in the FBX\n", label, wanted->name, name);
                differences++;
                continue;
            }
            float want_most = compare_most_moved(&want_place, wanted), got_most = compare_most_moved(&got_place, found);
            if (fabsf(want_most - got_most) > COMPARE_PLACE) {
                fprintf(stderr, "%s: morph %s of %s moves a vertex %g at most, glTF %g\n", label, wanted->name, name, got_most, want_most);
                differences++;
            }
        }
    }

    /* Bones, by name: where each was at bind, in the scene. */
    for (uint32_t skin = 0; skin < gltf->skin_count; skin++) {
        const fx_import_skin *wanted = &gltf->skins[skin];
        for (uint32_t joint = 0; joint < wanted->joint_count; joint++) {
            const char *name = gltf->nodes[wanted->joints[joint]].name;
            int32_t node = compare_node_named(fbx, name);
            if (node < 0) {
                fprintf(stderr, "%s: bone %s is not in the FBX\n", label, name);
                differences++;
                continue;
            }
            float want[3], got[3];
            compare_point(&gltf_world[wanted->joints[joint]], (float[3]){ 0, 0, 0 }, want);
            compare_point(&fbx_world[node], (float[3]){ 0, 0, 0 }, got);
            if (!compare_near(want, got, COMPARE_PLACE)) {
                fprintf(stderr, "%s: bone %s is at (%g %g %g), glTF (%g %g %g)\n", label, name, got[0], got[1], got[2], want[0], want[1], want[2]);
                differences++;
            }
        }
    }

    /* Clips, by name: where every named node is as each plays. */
    for (uint32_t clip = 0; clip < gltf->animation_count; clip++) {
        const fx_import_animation *wanted = &gltf->animations[clip];
        const fx_import_animation *found = NULL;
        for (uint32_t at = 0; at < fbx->animation_count && found == NULL; at++)
            if (strcmp(compare_clip_name(fbx->animations[at].name), compare_clip_name(wanted->name)) == 0) found = &fbx->animations[at];
        if (found == NULL) {
            fprintf(stderr, "%s: clip %s is not in the FBX\n", label, wanted->name);
            differences++;
            continue;
        }
        if (fabsf(found->duration - wanted->duration) > 1.0f / 30.0f) {
            fprintf(stderr, "%s: clip %s lasts %g s, glTF %g s\n", label, wanted->name, found->duration, wanted->duration);
            differences++;
        }
        for (uint32_t sample = 0; sample < COMPARE_SAMPLES; sample++) {
            float time = wanted->duration * (float)sample / (float)(COMPARE_SAMPLES - 1);
            compare_world(gltf, wanted, time, gltf_world);
            compare_world(fbx, found, time, fbx_world);
            for (uint32_t node = 0; node < gltf->node_count; node++) {
                int32_t other = compare_node_named(fbx, gltf->nodes[node].name);
                /* A skinned mesh is where its bones put it, not where its node is. */
                if (other < 0 || gltf->nodes[node].skin >= 0 || fbx->nodes[other].skin >= 0) continue;
                float want[3], got[3];
                compare_point(&gltf_world[node], (float[3]){ 0, 0, 0 }, want);
                compare_point(&fbx_world[other], (float[3]){ 0, 0, 0 }, got);
                if (!compare_near(want, got, COMPARE_PLACE * 5)) {
                    fprintf(stderr, "%s: in %s at %gs, %s is at (%g %g %g), glTF (%g %g %g)\n", label, wanted->name, time, gltf->nodes[node].name, got[0],
                            got[1], got[2], want[0], want[1], want[2]);
                    differences++;
                    break;
                }
            }
        }
    }
    free(fbx_world);
    free(gltf_world);
    return differences;
}

#endif
