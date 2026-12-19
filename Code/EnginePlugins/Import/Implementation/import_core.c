/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* The scene's memory, failing, the read entry point and what every reader
 * leaves for after it: the skins' bones, the meshes' bounds, the pictures'
 * usages, and what is made per mesh and per picture. */

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>

#include "import_internal.h"

enum {
    ARENA_BLOCK_SIZE = 256 * 1024,
    ARENA_ALIGNMENT = 16,
    /* Past this, an allocation is a block of its own. */
    ARENA_LARGE = ARENA_BLOCK_SIZE / 4,
    NOTE_LENGTH = 512,
    LIST_FIRST_CAPACITY = 8
};

static size_t aligned(size_t size) { return (size + ARENA_ALIGNMENT - 1) & ~(size_t)(ARENA_ALIGNMENT - 1); }

static const size_t block_header = (sizeof(arena_block) + ARENA_ALIGNMENT - 1) & ~(size_t)(ARENA_ALIGNMENT - 1);

void *arena_alloc(arena *memory, size_t size)
{
    size = aligned(size == 0 ? 1 : size);
    arena_block *head = memory->head;
    if (head != NULL && head->used + size <= head->size) {
        void *out = (uint8_t *)head + block_header + head->used;
        head->used += size;
        return out;
    }
    size_t capacity = size > ARENA_LARGE ? size : ARENA_BLOCK_SIZE;
    arena_block *block = malloc(block_header + capacity);
    if (block == NULL) return NULL;
    block->size = capacity;
    block->used = size;
    block->alone = size > ARENA_LARGE;
    /* A large one goes under the head, so the head's room is kept. */
    if (size > ARENA_LARGE && head != NULL) {
        block->next = head->next;
        head->next = block;
    } else {
        block->next = head;
        memory->head = block;
    }
    return (uint8_t *)block + block_header;
}

void *arena_zalloc(arena *memory, size_t size)
{
    void *out = arena_alloc(memory, size);
    if (out != NULL) memset(out, 0, size);
    return out;
}

void arena_free(arena *memory)
{
    arena_block *block = memory->head;
    while (block != NULL) {
        arena_block *next = block->next;
        free(block);
        block = next;
    }
    memory->head = NULL;
}

bool arena_give_back(arena *memory, const void *pointer)
{
    for (arena_block **link = &memory->head; *link != NULL; link = &(*link)->next) {
        arena_block *block = *link;
        if (block->alone && (const uint8_t *)block + block_header == pointer) {
            *link = block->next;
            free(block);
            return true;
        }
    }
    return false;
}

char *arena_text(arena *memory, const char *text, size_t length)
{
    char *out = arena_alloc(memory, length + 1);
    if (out == NULL) return NULL;
    if (length > 0) memcpy(out, text, length);
    out[length] = 0;
    return out;
}

static char *arena_vformat(arena *memory, const char *format, va_list args)
{
    char buffer[NOTE_LENGTH];
    int length = vsnprintf(buffer, sizeof buffer, format, args);
    if (length < 0) length = 0;
    if ((size_t)length >= sizeof buffer) length = (int)sizeof buffer - 1;
    return arena_text(memory, buffer, (size_t)length);
}

char *arena_format(arena *memory, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    char *out = arena_vformat(memory, format, args);
    va_end(args);
    return out;
}

void *list_push(arena *memory, list *items, size_t item_size)
{
    if (items->count == items->capacity) {
        uint32_t capacity = items->capacity == 0 ? LIST_FIRST_CAPACITY : items->capacity * 2;
        void *grown = arena_alloc(memory, item_size * capacity);
        if (grown == NULL) return NULL;
        if (items->count > 0) memcpy(grown, items->items, item_size * items->count);
        items->items = grown;
        items->capacity = capacity;
    }
    void *out = (uint8_t *)items->items + item_size * items->count++;
    memset(out, 0, item_size);
    return out;
}

/* ---------------------------------------------------------------- failing */

void import_fail(import_context *context, fx_import_status status) { longjmp(context->jump, (int)status); }

void *import_alloc(import_context *context, size_t size)
{
    void *out = arena_alloc(context->keep, size);
    if (out == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    return out;
}

void *import_zalloc(import_context *context, size_t size)
{
    void *out = arena_zalloc(context->keep, size);
    if (out == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    return out;
}

void *import_scratch(import_context *context, size_t size)
{
    void *out = arena_alloc(context->scratch, size);
    if (out == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    return out;
}

/* The scene's own memory: notes come from any thread that processes a mesh
 * or a picture, and a picture is given back from any. */
static atomic_flag memory_lock = ATOMIC_FLAG_INIT;

void import_note(import_context *context, const char *format, ...)
{
    import_scene *held = context->scene;
    while (atomic_flag_test_and_set_explicit(&memory_lock, memory_order_acquire)) { }
    va_list args;
    va_start(args, format);
    char *text = arena_vformat(&held->memory, format, args);
    va_end(args);
    const char **slot = text != NULL ? LIST_PUSH(&held->memory, &held->notes, const char *) : NULL;
    if (slot != NULL) *slot = text;
    held->scene.notes = LIST_AT(held->notes, const char *const);
    held->scene.note_count = held->notes.count;
    atomic_flag_clear_explicit(&memory_lock, memory_order_release);
}

const uint8_t *import_fetch(import_context *context, arena *into, const char *uri, size_t *size)
{
    const fx_import_options *options = &context->scene->options;
    *size = 0;
    if (options->fetch == NULL) return NULL;
    size_t length = 0;
    const uint8_t *bytes = options->fetch(options->fetch_context, uri, &length);
    if (bytes == NULL) return NULL;
    uint8_t *copy = arena_alloc(into, length);
    if (copy != NULL) memcpy(copy, bytes, length);
    if (options->release != NULL) options->release(options->fetch_context, bytes, length);
    if (copy == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    *size = length;
    return copy;
}

/* ----------------------------------------------------------------- numbers */

quat quat_norm(quat value)
{
    float length = sqrtf(value.x * value.x + value.y * value.y + value.z * value.z + value.w * value.w);
    if (length < 1e-20f) {
        quat identity = { 0, 0, 0, 1 };
        return identity;
    }
    quat out = { value.x / length, value.y / length, value.z / length, value.w / length };
    return out;
}

quat quat_mul(quat first, quat second)
{
    quat out = {
        first.w * second.x + first.x * second.w + first.y * second.z - first.z * second.y,
        first.w * second.y - first.x * second.z + first.y * second.w + first.z * second.x,
        first.w * second.z + first.x * second.y - first.y * second.x + first.z * second.w,
        first.w * second.w - first.x * second.x - first.y * second.y - first.z * second.z,
    };
    return out;
}

vec3 quat_rotate(quat turn, vec3 value)
{
    vec3 axis = v3(turn.x, turn.y, turn.z);
    vec3 twice = v3_scale(v3_cross(axis, value), 2.0f);
    return v3_add(v3_add(value, v3_scale(twice, turn.w)), v3_cross(axis, twice));
}

quat quat_from_mat3(const float *columns)
{
    /* columns[column * 3 + row] */
    float xx = columns[0], yx = columns[3], zx = columns[6];
    float xy = columns[1], yy = columns[4], zy = columns[7];
    float xz = columns[2], yz = columns[5], zz = columns[8];
    float trace = xx + yy + zz;
    quat out;
    if (trace > 0) {
        float root = sqrtf(trace + 1.0f) * 2.0f;
        out.w = 0.25f * root;
        out.x = (yz - zy) / root;
        out.y = (zx - xz) / root;
        out.z = (xy - yx) / root;
    } else if (xx > yy && xx > zz) {
        float root = sqrtf(1.0f + xx - yy - zz) * 2.0f;
        out.w = (yz - zy) / root;
        out.x = 0.25f * root;
        out.y = (yx + xy) / root;
        out.z = (zx + xz) / root;
    } else if (yy > zz) {
        float root = sqrtf(1.0f + yy - xx - zz) * 2.0f;
        out.w = (zx - xz) / root;
        out.x = (yx + xy) / root;
        out.y = 0.25f * root;
        out.z = (zy + yz) / root;
    } else {
        float root = sqrtf(1.0f + zz - xx - yy) * 2.0f;
        out.w = (xy - yx) / root;
        out.x = (zx + xz) / root;
        out.y = (zy + yz) / root;
        out.z = 0.25f * root;
    }
    return quat_norm(out);
}

mat4 mat4_identity(void)
{
    mat4 out = { { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 } };
    return out;
}

mat4 mat4_mul(mat4 first, mat4 second)
{
    mat4 out;
    for (int column = 0; column < 4; column++)
        for (int row = 0; row < 4; row++) {
            float sum = 0;
            for (int inner = 0; inner < 4; inner++) sum += first.m[inner * 4 + row] * second.m[column * 4 + inner];
            out.m[column * 4 + row] = sum;
        }
    return out;
}

mat4 mat4_from_trs(vec3 translation, quat rotation, vec3 scale)
{
    float x = rotation.x, y = rotation.y, z = rotation.z, w = rotation.w;
    mat4 out = { { (1 - 2 * (y * y + z * z)) * scale.x, (2 * (x * y + z * w)) * scale.x, (2 * (x * z - y * w)) * scale.x, 0,
                   (2 * (x * y - z * w)) * scale.y, (1 - 2 * (x * x + z * z)) * scale.y, (2 * (y * z + x * w)) * scale.y, 0,
                   (2 * (x * z + y * w)) * scale.z, (2 * (y * z - x * w)) * scale.z, (1 - 2 * (x * x + y * y)) * scale.z, 0,
                   translation.x, translation.y, translation.z, 1 } };
    return out;
}

bool mat4_invert(mat4 value, mat4 *out)
{
    const float *a = value.m;
    float inverse[16];
    inverse[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inverse[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inverse[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inverse[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inverse[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inverse[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inverse[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inverse[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inverse[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inverse[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inverse[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inverse[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inverse[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inverse[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inverse[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inverse[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    float determinant = a[0] * inverse[0] + a[1] * inverse[4] + a[2] * inverse[8] + a[3] * inverse[12];
    if (fabsf(determinant) < 1e-30f) return false;
    for (int element = 0; element < 16; element++) out->m[element] = inverse[element] / determinant;
    return true;
}

vec3 mat4_point(mat4 matrix, vec3 point)
{
    const float *m = matrix.m;
    return v3(m[0] * point.x + m[4] * point.y + m[8] * point.z + m[12], m[1] * point.x + m[5] * point.y + m[9] * point.z + m[13],
              m[2] * point.x + m[6] * point.y + m[10] * point.z + m[14]);
}

vec3 mat4_direction(mat4 matrix, vec3 direction)
{
    const float *m = matrix.m;
    return v3(m[0] * direction.x + m[4] * direction.y + m[8] * direction.z, m[1] * direction.x + m[5] * direction.y + m[9] * direction.z,
              m[2] * direction.x + m[6] * direction.y + m[10] * direction.z);
}

void mat4_decompose(mat4 matrix, vec3 *translation, quat *rotation, vec3 *scale)
{
    const float *m = matrix.m;
    *translation = v3(m[12], m[13], m[14]);
    vec3 axes[3] = { v3(m[0], m[1], m[2]), v3(m[4], m[5], m[6]), v3(m[8], m[9], m[10]) };
    vec3 sizes = v3(v3_length(axes[0]), v3_length(axes[1]), v3_length(axes[2]));
    /* A mirror is a size below nought along x. */
    if (v3_dot(v3_cross(axes[0], axes[1]), axes[2]) < 0) sizes.x = -sizes.x;
    *scale = sizes;
    float columns[9];
    const float lengths[3] = { sizes.x, sizes.y, sizes.z };
    for (int axis = 0; axis < 3; axis++) {
        vec3 unit = v3_scale(axes[axis], fabsf(lengths[axis]) > 1e-20f ? 1.0f / lengths[axis] : 0.0f);
        v3_store(unit, columns + axis * 3);
    }
    *rotation = quat_from_mat3(columns);
}

float srgb_to_linear(float value)
{
    float x = value < 0 ? 0 : value;
    return x <= 0.04045f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f);
}

void normalize_weights(float *weights)
{
    float sum = weights[0] + weights[1] + weights[2] + weights[3];
    if (sum <= 1e-6f) {
        weights[0] = 1;
        weights[1] = weights[2] = weights[3] = 0;
        return;
    }
    for (int slot = 0; slot < 4; slot++) weights[slot] /= sum;
}

/* A way square to `normal`, for a vertex whose coordinates say nothing of one. */
static vec3 any_square_to(vec3 normal)
{
    vec3 other = fabsf(normal.x) < 0.9f ? v3(1, 0, 0) : v3(0, 1, 0);
    return v3_norm_or(v3_sub(other, v3_scale(normal, v3_dot(normal, other))), v3(1, 0, 0));
}

void mesh_tangents(mesh_build *mesh, uint32_t first_vertex, uint32_t first_index)
{
    float *tangents = mesh->tangents;
    memset(tangents + (size_t)first_vertex * 4, 0, sizeof(float) * 4 * (mesh->vertex_count - first_vertex));
    for (uint32_t corner = first_index; corner + 3 <= mesh->index_count; corner += 3) {
        const uint32_t *three = mesh->indices + corner;
        vec3 p0 = v3_load(mesh->positions + three[0] * 3);
        vec3 edge1 = v3_sub(v3_load(mesh->positions + three[1] * 3), p0);
        vec3 edge2 = v3_sub(v3_load(mesh->positions + three[2] * 3), p0);
        const float *uv0 = mesh->uv0 + three[0] * 2, *uv1 = mesh->uv0 + three[1] * 2, *uv2 = mesh->uv0 + three[2] * 2;
        float du1 = uv1[0] - uv0[0], dv1 = uv1[1] - uv0[1], du2 = uv2[0] - uv0[0], dv2 = uv2[1] - uv0[1];
        float area = du1 * dv2 - du2 * dv1;
        if (fabsf(area) < 1e-12f) continue;
        float reciprocal = 1.0f / area;
        vec3 u_way = v3_scale(v3_sub(v3_scale(edge1, dv2), v3_scale(edge2, dv1)), reciprocal);
        vec3 v_way = v3_scale(v3_sub(v3_scale(edge2, du1), v3_scale(edge1, du2)), reciprocal);
        for (int at = 0; at < 3; at++) {
            float *tangent = tangents + (size_t)three[at] * 4;
            tangent[0] += u_way.x;
            tangent[1] += u_way.y;
            tangent[2] += u_way.z;
            /* The handedness, summed as a vote. */
            vec3 normal = v3_load(mesh->normals + three[at] * 3);
            tangent[3] += v3_dot(v3_cross(normal, u_way), v_way) < 0 ? -1.0f : 1.0f;
        }
    }
    for (uint32_t vertex = first_vertex; vertex < mesh->vertex_count; vertex++) {
        float *tangent = tangents + (size_t)vertex * 4;
        vec3 normal = v3_load(mesh->normals + vertex * 3);
        vec3 summed = v3(tangent[0], tangent[1], tangent[2]);
        vec3 square = v3_sub(summed, v3_scale(normal, v3_dot(normal, summed)));
        vec3 way = v3_length(square) > 1e-20f ? v3_scale(square, 1.0f / v3_length(square)) : any_square_to(normal);
        float hand = tangent[3] < 0 ? -1.0f : 1.0f;
        v3_store(way, tangent);
        tangent[3] = hand;
    }
}

/* ------------------------------------------------------------ after reading */

/* The joint of `skin` that node `node` is, or -1. */
static int32_t joint_of(const fx_import_skin *skin, uint32_t node)
{
    for (uint32_t joint = 0; joint < skin->joint_count; joint++)
        if (skin->joints[joint] == node) return (int32_t)joint;
    return -1;
}

static mat4 local_of(const fx_import_node *node)
{
    return mat4_from_trs(v3_load(node->translation), (quat){ node->rotation[0], node->rotation[1], node->rotation[2], node->rotation[3] },
                         v3_load(node->scale));
}

/* Where `node` is from `from`, one of its ancestors, or the scene's root for none. */
static mat4 place_from(const fx_import_scene *scene, int32_t from, uint32_t node)
{
    mat4 out = local_of(&scene->nodes[node]);
    int32_t up = scene->nodes[node].parent;
    uint32_t steps = 0;
    while (up >= 0 && up != from && steps++ < scene->node_count) {
        out = mat4_mul(local_of(&scene->nodes[up]), out);
        up = scene->nodes[up].parent;
    }
    return out;
}

/* Each skin's bones: as the Zig engine's skeletons have them. */
static void skin_bones(import_context *context, fx_import_skin *skin)
{
    const fx_import_scene *scene = &context->scene->scene;
    int32_t owner = FX_IMPORT_NONE;
    for (uint32_t joint = 0; joint < skin->joint_count && owner == FX_IMPORT_NONE; joint++) {
        bool top = true;
        uint32_t steps = 0;
        for (int32_t up = scene->nodes[skin->joints[joint]].parent; up >= 0 && steps++ < scene->node_count; up = scene->nodes[up].parent)
            if (joint_of(skin, (uint32_t)up) >= 0) {
                top = false;
                break;
            }
        if (top) {
            owner = scene->nodes[skin->joints[joint]].parent;
            break;
        }
    }
    skin->skeleton = owner;
    int32_t *parents = KEEP_ARRAY(context, int32_t, skin->joint_count);
    float *rests = KEEP_ARRAY(context, float, (size_t)skin->joint_count * 10);
    for (uint32_t joint = 0; joint < skin->joint_count; joint++) {
        uint32_t node = skin->joints[joint];
        int32_t parent = FX_IMPORT_NONE;
        int32_t from = owner;
        uint32_t steps = 0;
        for (int32_t up = scene->nodes[node].parent; up >= 0 && steps++ < scene->node_count; up = scene->nodes[up].parent) {
            int32_t found = joint_of(skin, (uint32_t)up);
            if (found >= 0) {
                parent = found;
                from = up;
                break;
            }
            if (owner >= 0 && up == owner) break;
        }
        mat4 local = place_from(scene, parent < 0 && owner < 0 ? FX_IMPORT_NONE : from, node);
        vec3 translation, scale;
        quat rotation;
        mat4_decompose(local, &translation, &rotation, &scale);
        float *rest = rests + (size_t)joint * 10;
        v3_store(translation, rest);
        rest[3] = rotation.x;
        rest[4] = rotation.y;
        rest[5] = rotation.z;
        rest[6] = rotation.w;
        v3_store(scale, rest + 7);
        parents[joint] = parent;
    }
    skin->bone_parents = parents;
    skin->bone_rests = rests;
}

static void mark_usage(fx_import_scene *scene, const fx_import_texture_ref *ref, uint32_t usage)
{
    if (ref->image >= 0 && (uint32_t)ref->image < scene->image_count) ((fx_import_image *)scene->images)[ref->image].usage |= usage;
}

void scene_finish(import_context *context)
{
    fx_import_scene *scene = &context->scene->scene;
    for (uint32_t skin = 0; skin < scene->skin_count; skin++) skin_bones(context, (fx_import_skin *)&scene->skins[skin]);
    for (uint32_t index = 0; index < scene->mesh_count; index++) {
        fx_import_mesh *mesh = &((fx_import_mesh *)scene->meshes)[index];
        vec3 low = v3(0, 0, 0), high = v3(0, 0, 0);
        for (uint32_t vertex = 0; vertex < mesh->vertex_count; vertex++) {
            vec3 place = v3_load(mesh->positions + vertex * 3);
            low = vertex == 0 ? place : v3_min(low, place);
            high = vertex == 0 ? place : v3_max(high, place);
        }
        v3_store(low, mesh->bounds_min);
        v3_store(high, mesh->bounds_max);
    }
    for (uint32_t index = 0; index < scene->material_count; index++) {
        const fx_import_material *material = &scene->materials[index];
        const uint32_t color = FX_IMPORT_USAGE_COLOR, data = FX_IMPORT_USAGE_DATA, normal = FX_IMPORT_USAGE_NORMAL;
        mark_usage(scene, &material->base_color_texture, color);
        mark_usage(scene, &material->emissive_texture, color);
        mark_usage(scene, &material->sheen_color_texture, color);
        mark_usage(scene, &material->specular_color_texture, color);
        mark_usage(scene, &material->normal_texture, normal);
        mark_usage(scene, &material->clearcoat_normal_texture, normal);
        const fx_import_texture_ref *numbers[] = {
            &material->metallic_roughness_texture, &material->occlusion_texture, &material->specular_texture,
            &material->clearcoat_texture, &material->clearcoat_roughness_texture, &material->sheen_roughness_texture,
            &material->transmission_texture, &material->thickness_texture, &material->iridescence_texture,
            &material->iridescence_thickness_texture, &material->anisotropy_texture,
        };
        for (size_t at = 0; at < sizeof numbers / sizeof numbers[0]; at++) mark_usage(scene, numbers[at], data);
        const fx_import_mtoon *toon = material->mtoon;
        if (toon != NULL) {
            mark_usage(scene, &toon->base_color_texture, color);
            mark_usage(scene, &toon->emissive_texture, color);
            mark_usage(scene, &toon->shade_multiply_texture, color);
            mark_usage(scene, &toon->matcap_texture, color);
            mark_usage(scene, &toon->rim_multiply_texture, color);
            mark_usage(scene, &toon->normal_texture, normal);
            mark_usage(scene, &toon->shading_shift_texture, data);
            mark_usage(scene, &toon->outline_width_texture, data);
            mark_usage(scene, &toon->uv_animation_mask_texture, data);
        }
    }
    /* A picture no material shows is taken for colour: an avatar's thumbnail. */
    for (uint32_t index = 0; index < scene->image_count; index++) {
        fx_import_image *image = &((fx_import_image *)scene->images)[index];
        if (image->usage == 0) image->usage = FX_IMPORT_USAGE_COLOR;
        /* A normal map that is also shown as a colour is kept as one. */
        if ((image->usage & FX_IMPORT_USAGE_NORMAL) && (image->usage & (FX_IMPORT_USAGE_COLOR | FX_IMPORT_USAGE_DATA))) {
            import_note(context, "the picture %s is a normal map and a colour: it is kept as a colour", image->name);
            image->usage &= ~(uint32_t)FX_IMPORT_USAGE_NORMAL;
        }
    }
}

void scene_rescale(import_context *context, float factor)
{
    fx_import_scene *scene = &context->scene->scene;
    for (uint32_t index = 0; index < scene->node_count; index++)
        for (uint32_t axis = 0; axis < 3; axis++) ((fx_import_node *)scene->nodes)[index].translation[axis] *= factor;
    for (uint32_t index = 0; index < scene->mesh_count; index++) {
        const fx_import_mesh *mesh = &scene->meshes[index];
        float *positions = (float *)mesh->positions;
        for (uint32_t at = 0; at < mesh->vertex_count * 3; at++) positions[at] *= factor;
        for (uint32_t morph = 0; morph < mesh->morph_count; morph++) {
            fx_import_morph_delta *deltas = (fx_import_morph_delta *)mesh->morphs[morph].deltas;
            for (uint32_t at = 0; at < mesh->morphs[morph].delta_count; at++)
                for (uint32_t axis = 0; axis < 3; axis++) deltas[at].position[axis] *= factor;
        }
    }
    /* A bind matrix takes the model's place to the bone's: its place moves. */
    for (uint32_t index = 0; index < scene->skin_count; index++) {
        float *binds = (float *)scene->skins[index].inverse_binds;
        for (uint32_t joint = 0; joint < scene->skins[index].joint_count; joint++)
            for (uint32_t axis = 0; axis < 3; axis++) binds[joint * 16 + 12 + axis] *= factor;
    }
    for (uint32_t index = 0; index < scene->animation_count; index++)
        for (uint32_t at = 0; at < scene->animations[index].channel_count; at++) {
            const fx_import_channel *channel = &scene->animations[index].channels[at];
            if (channel->path != FX_IMPORT_PATH_TRANSLATION) continue;
            uint32_t values = channel->key_count * channel->width * (channel->interpolation == FX_IMPORT_CUBIC ? 3 : 1);
            for (uint32_t value = 0; value < values; value++) ((float *)channel->values)[value] *= factor;
        }
    for (uint32_t index = 0; index < scene->camera_count; index++) {
        fx_import_camera *camera = (fx_import_camera *)&scene->cameras[index];
        camera->znear *= factor, camera->zfar *= factor, camera->ymag *= factor;
    }
    for (uint32_t index = 0; index < scene->light_count; index++) ((fx_import_light *)&scene->lights[index])->range *= factor;
    for (uint32_t index = 0; index < scene->material_count; index++) {
        fx_import_mtoon *toon = (fx_import_mtoon *)scene->materials[index].mtoon;
        if (toon != NULL && toon->outline_mode == FX_IMPORT_OUTLINE_WORLD) toon->outline_width *= factor;
    }
    fx_import_avatar *avatar = context->scene->avatar;
    if (avatar != NULL) {
        for (uint32_t axis = 0; axis < 3; axis++) avatar->look_at.offset[axis] *= factor;
        for (uint32_t index = 0; index < avatar->collider_count; index++) {
            fx_import_collider *collider = (fx_import_collider *)&avatar->colliders[index];
            collider->radius *= factor;
            for (uint32_t axis = 0; axis < 3; axis++) collider->offset[axis] *= factor, collider->tail[axis] *= factor;
        }
        for (uint32_t index = 0; index < avatar->spring_count; index++)
            for (uint32_t at = 0; at < avatar->springs[index].joint_count; at++) ((fx_import_spring_joint *)&avatar->springs[index].joints[at])->hit_radius *= factor;
    }
    if (scene->motion != NULL)
        for (uint32_t axis = 0; axis < 3; axis++) ((fx_import_motion *)scene->motion)->offset_from_head[axis] *= factor;
}

/* -------------------------------------------------------------- the API */

fx_import_options fx_import_default_options(void)
{
    fx_import_options options;
    memset(&options, 0, sizeof options);
    options.flags = FX_IMPORT_MESHLETS | FX_IMPORT_CLUSTER_LOD | FX_IMPORT_TOON | FX_IMPORT_DECODE_IMAGES | FX_IMPORT_COMPRESS_IMAGES;
    options.scale = 1.0f;
    return options;
}

uint32_t fx_import_abi_version(void) { return FX_IMPORT_ABI_VERSION; }

int32_t fx_import_detect(const uint8_t *bytes, size_t size)
{
    static const char fbx_binary[] = "Kaydara FBX Binary";
    if (bytes == NULL) return -1;
    if (size >= 4 && memcmp(bytes, "glTF", 4) == 0) return FX_IMPORT_SOURCE_GLB;
    if (size >= sizeof fbx_binary - 1 && memcmp(bytes, fbx_binary, sizeof fbx_binary - 1) == 0) return FX_IMPORT_SOURCE_FBX_BINARY;
    /* Text: a JSON object, or an FBX's "; FBX 7.x project file" and its sections. */
    size_t at = 0;
    if (size >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) at = 3;
    while (at < size && (bytes[at] == ' ' || bytes[at] == '\t' || bytes[at] == '\r' || bytes[at] == '\n')) at++;
    if (at < size && bytes[at] == '{') return FX_IMPORT_SOURCE_GLTF;
    if (at < size && (bytes[at] == ';' || (size - at >= 18 && memcmp(bytes + at, "FBXHeaderExtension", 18) == 0)))
        return FX_IMPORT_SOURCE_FBX_ASCII;
    return -1;
}

static import_scene *scene_alloc(const fx_import_options *options)
{
    import_scene *held = calloc(1, sizeof *held);
    if (held == NULL) return NULL;
    held->options = options != NULL ? *options : fx_import_default_options();
    if (!(held->options.scale > 0) || !isfinite(held->options.scale)) held->options.scale = 1.0f;
    held->scene.abi_version = FX_IMPORT_ABI_VERSION;
    held->scene.unit_in_metres = 1.0f;
    return held;
}

void fx_import_free(fx_import_scene *scene)
{
    if (scene == NULL) return;
    import_scene *held = (import_scene *)scene;
    if (held->mesh_memory != NULL)
        for (uint32_t index = 0; index < scene->mesh_count; index++) arena_free(&held->mesh_memory[index]);
    if (held->image_memory != NULL)
        for (uint32_t index = 0; index < scene->image_count; index++) arena_free(&held->image_memory[index]);
    free(held->mesh_memory);
    free(held->image_memory);
    arena_free(&held->memory);
    free(held);
}

/* The rest of reading a scene, within its jump: each mesh's bounds, the
 * reading's scratch let go, room for what is made of each mesh and
 * picture, and what the options ask made; the scene freed if that fails. */
static fx_import_status scene_complete(import_context *context, fx_import_scene **scene)
{
    import_scene *held = context->scene;
    scene_finish(context);
    arena_free(context->scratch);
    held->mesh_memory = calloc(held->scene.mesh_count + 1, sizeof(arena));
    held->image_memory = calloc(held->scene.image_count + 1, sizeof(arena));
    held->mesh_done = KEEP_ZARRAY(context, uint8_t, held->scene.mesh_count + 1);
    held->image_done = KEEP_ZARRAY(context, uint8_t, held->scene.image_count + 1);
    if (held->mesh_memory == NULL || held->image_memory == NULL) {
        fx_import_free(&held->scene);
        return FX_IMPORT_OUT_OF_MEMORY;
    }
    const uint32_t flags = held->options.flags;
    fx_import_status status = FX_IMPORT_OK;
    for (uint32_t index = 0; index < held->scene.mesh_count && status == FX_IMPORT_OK; index++)
        status = fx_import_process_mesh(&held->scene, index, flags);
    if (status == FX_IMPORT_OK && (flags & FX_IMPORT_TOON)) fx_import_finish_toon(&held->scene);
    for (uint32_t index = 0; index < held->scene.image_count && status == FX_IMPORT_OK; index++)
        status = fx_import_process_image(&held->scene, index, flags, held->options.max_image_size);
    if (status != FX_IMPORT_OK) {
        fx_import_free(&held->scene);
        return status;
    }
    *scene = &held->scene;
    return FX_IMPORT_OK;
}

fx_import_status fx_import_read(const uint8_t *bytes, size_t size, const fx_import_options *options, fx_import_scene **scene)
{
    if (scene == NULL) return FX_IMPORT_INVALID_ARGUMENT;
    *scene = NULL;
    if (bytes == NULL) return FX_IMPORT_INVALID_ARGUMENT;
    int32_t source = fx_import_detect(bytes, size);
    if (source < 0) return FX_IMPORT_UNKNOWN_FORMAT;
    import_scene *held = scene_alloc(options);
    if (held == NULL) return FX_IMPORT_OUT_OF_MEMORY;
    held->scene.source = (uint32_t)source;
    arena scratch = { 0 };
    import_context context;
    context.keep = &held->memory;
    context.scratch = &scratch;
    context.scene = held;
    int failed = setjmp(context.jump);
    if (failed != 0) {
        arena_free(&scratch);
        fx_import_free(&held->scene);
        return (fx_import_status)failed;
    }
    if (source == FX_IMPORT_SOURCE_GLTF || source == FX_IMPORT_SOURCE_GLB)
        gltf_read(&context, bytes, size);
    else
        fbx_read(&context, bytes, size);
    fx_import_status status = scene_complete(&context, scene);
    arena_free(&scratch);
    return status;
}

/* A mesh made in code, copied as the scene's only mesh. */
static void mesh_take(import_context *context, const fx_import_mesh_input *input)
{
    uint32_t vertices = input->vertex_count, indices = input->index_count;
    mesh_build built = { vertices, indices, KEEP_ARRAY(context, float, (size_t)vertices * 3 + 3), KEEP_ARRAY(context, float, (size_t)vertices * 3 + 3),
                         KEEP_ARRAY(context, float, (size_t)vertices * 4 + 4), KEEP_ZARRAY(context, float, (size_t)vertices * 2 + 2), NULL, NULL, NULL,
                         NULL, KEEP_ARRAY(context, uint32_t, (size_t)indices + 1) };
    memcpy(built.positions, input->positions, sizeof(float) * 3 * vertices);
    memcpy(built.normals, input->normals, sizeof(float) * 3 * vertices);
    if (input->uv0 != NULL) memcpy(built.uv0, input->uv0, sizeof(float) * 2 * vertices);
    memcpy(built.indices, input->indices, sizeof(uint32_t) * indices);
    mesh_tangents(&built, 0, 0);
    uint32_t surface_count = input->surfaces != NULL ? input->surface_count : 1;
    fx_import_surface *surfaces = KEEP_ZARRAY(context, fx_import_surface, surface_count);
    if (input->surfaces != NULL) memcpy(surfaces, input->surfaces, sizeof(fx_import_surface) * surface_count);
    else surfaces[0] = (fx_import_surface){ 0, indices, FX_IMPORT_NONE, FX_IMPORT_TOON_PART_NONE };
    fx_import_mesh *mesh = KEEP_ZARRAY(context, fx_import_mesh, 1);
    mesh->name = "mesh";
    mesh->vertex_count = vertices;
    mesh->index_count = indices;
    mesh->surface_count = surface_count;
    mesh->positions = built.positions;
    mesh->normals = built.normals;
    mesh->tangents = built.tangents;
    mesh->uv0 = built.uv0;
    mesh->indices = built.indices;
    mesh->surfaces = surfaces;
    context->scene->scene.meshes = mesh;
    context->scene->scene.mesh_count = 1;
}

fx_import_status fx_import_mesh_scene(const fx_import_mesh_input *input, uint32_t flags, fx_import_scene **scene)
{
    if (scene == NULL) return FX_IMPORT_INVALID_ARGUMENT;
    *scene = NULL;
    if (input == NULL || input->positions == NULL || input->normals == NULL || input->indices == NULL || input->index_count % 3 != 0 ||
        (input->surfaces == NULL && input->surface_count > 1))
        return FX_IMPORT_INVALID_ARGUMENT;
    for (uint32_t at = 0; at < input->index_count; at++)
        if (input->indices[at] >= input->vertex_count) return FX_IMPORT_INVALID_ARGUMENT;
    for (uint32_t at = 0; input->surfaces != NULL && at < input->surface_count; at++) {
        const fx_import_surface *surface = &input->surfaces[at];
        if (surface->first_index % 3 != 0 || surface->index_count % 3 != 0 || surface->first_index > input->index_count ||
            surface->index_count > input->index_count - surface->first_index)
            return FX_IMPORT_INVALID_ARGUMENT;
    }
    fx_import_options options = fx_import_default_options();
    options.flags = flags & (FX_IMPORT_MESHLETS | FX_IMPORT_CLUSTER_LOD);
    import_scene *held = scene_alloc(&options);
    if (held == NULL) return FX_IMPORT_OUT_OF_MEMORY;
    held->scene.source = FX_IMPORT_SOURCE_MESH;
    arena scratch = { 0 };
    import_context context;
    context.keep = &held->memory;
    context.scratch = &scratch;
    context.scene = held;
    int failed = setjmp(context.jump);
    if (failed != 0) {
        arena_free(&scratch);
        fx_import_free(&held->scene);
        return (fx_import_status)failed;
    }
    mesh_take(&context, input);
    fx_import_status status = scene_complete(&context, scene);
    arena_free(&scratch);
    return status;
}


enum { DONE_MESHLETS = 1, DONE_CLUSTER_LOD = 2, DONE_TOON = 4, DONE_DECODED = 1, DONE_COMPRESSED = 2 };

fx_import_status fx_import_process_mesh(fx_import_scene *scene, uint32_t index, uint32_t flags)
{
    if (scene == NULL || index >= scene->mesh_count) return FX_IMPORT_INVALID_ARGUMENT;
    import_scene *held = (import_scene *)scene;
    arena scratch = { 0 };
    import_context context;
    context.keep = &held->mesh_memory[index];
    context.scratch = &scratch;
    context.scene = held;
    int failed = setjmp(context.jump);
    if (failed != 0) {
        arena_free(&scratch);
        return (fx_import_status)failed;
    }
    fx_import_mesh *mesh = &SCENE_MESHES(held)[index];
    uint8_t *done = &held->mesh_done[index];
    bool want_lod = (flags & FX_IMPORT_CLUSTER_LOD) != 0;
    bool want_meshlets = want_lod || (flags & FX_IMPORT_MESHLETS) != 0;
    /* Made again with their levels where they were made without. */
    if ((want_lod && !(*done & DONE_CLUSTER_LOD)) || (want_meshlets && !(*done & DONE_MESHLETS))) {
        meshlets_build(&context, mesh, want_lod);
        *done |= DONE_MESHLETS | (want_lod ? DONE_CLUSTER_LOD : 0);
    }
    if ((flags & FX_IMPORT_TOON) && !(*done & DONE_TOON)) {
        toon_mesh(&context, index);
        *done |= DONE_TOON;
    }
    arena_free(&scratch);
    return FX_IMPORT_OK;
}

void fx_import_finish_toon(fx_import_scene *scene)
{
    if (scene == NULL) return;
    import_scene *held = (import_scene *)scene;
    arena scratch = { 0 };
    import_context context;
    context.keep = &held->memory;
    context.scratch = &scratch;
    context.scene = held;
    if (setjmp(context.jump) == 0) toon_finish(&context);
    arena_free(&scratch);
}

fx_import_status fx_import_process_image(fx_import_scene *scene, uint32_t index, uint32_t flags, uint32_t max_size)
{
    if (scene == NULL || index >= scene->image_count) return FX_IMPORT_INVALID_ARGUMENT;
    import_scene *held = (import_scene *)scene;
    uint8_t *done = &held->image_done[index];
    bool compress = (flags & FX_IMPORT_COMPRESS_IMAGES) != 0;
    if (!compress && !(flags & FX_IMPORT_DECODE_IMAGES)) return FX_IMPORT_OK;
    if ((*done & DONE_COMPRESSED) || (!compress && (*done & DONE_DECODED))) return FX_IMPORT_OK;
    arena scratch = { 0 };
    import_context context;
    context.keep = &held->image_memory[index];
    context.scratch = &scratch;
    context.scene = held;
    int failed = setjmp(context.jump);
    if (failed != 0) {
        arena_free(&scratch);
        return (fx_import_status)failed;
    }
    image_process(&context, &SCENE_IMAGES(held)[index], flags, max_size);
    *done |= DONE_DECODED | (compress ? DONE_COMPRESSED : 0);
    arena_free(&scratch);
    return FX_IMPORT_OK;
}

void fx_import_release_image(fx_import_scene *scene, uint32_t index)
{
    if (scene == NULL || index >= scene->image_count) return;
    import_scene *held = (import_scene *)scene;
    fx_import_image *image = &SCENE_IMAGES(held)[index];
    /* Its stored bytes where they were copied whole, and what was made of them. */
    while (atomic_flag_test_and_set_explicit(&memory_lock, memory_order_acquire)) { }
    if (image->encoded != NULL) arena_give_back(&held->memory, image->encoded);
    atomic_flag_clear_explicit(&memory_lock, memory_order_release);
    if (held->image_memory != NULL) arena_free(&held->image_memory[index]);
    image->encoded = NULL, image->encoded_size = 0, image->pixels = NULL;
    image->data = NULL, image->data_size = 0, image->mip_count = 0;
    held->image_done[index] = DONE_DECODED | DONE_COMPRESSED;
}
