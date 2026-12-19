/* SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef FLUXION_IMPORT_INTERNAL_H
#define FLUXION_IMPORT_INTERNAL_H

/* What the parts of the core share: memory, failing, numbers, the JSON
 * document glTF is read from, and the scene as it is being made. */

#include <math.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "fluxion_import.h"

/* ------------------------------------------------------------------ memory */

/* Blocks freed all at once. A large allocation is a block of its own, and
 * may be given back before the rest. */
typedef struct arena_block {
    struct arena_block *next;
    size_t size;
    size_t used;
    bool alone;
} arena_block;

typedef struct arena {
    arena_block *head;
} arena;

void *arena_alloc(arena *memory, size_t size);
void *arena_zalloc(arena *memory, size_t size);
void arena_free(arena *memory);
/* A large allocation given back on its own: false where pointer is none. */
bool arena_give_back(arena *memory, const void *pointer);
char *arena_text(arena *memory, const char *text, size_t length);
char *arena_format(arena *memory, const char *format, ...);

#define ARENA_ARRAY(memory, type, count) ((type *)arena_alloc((memory), sizeof(type) * (size_t)(count)))
#define ARENA_ZARRAY(memory, type, count) ((type *)arena_zalloc((memory), sizeof(type) * (size_t)(count)))

/* A list grown in scratch memory, its last buffer copied out when done. */
typedef struct list {
    void *items;
    uint32_t count;
    uint32_t capacity;
} list;

void *list_push(arena *memory, list *items, size_t item_size);
#define LIST_PUSH(memory, items, type) ((type *)list_push((memory), (items), sizeof(type)))
#define LIST_AT(held, type) ((type *)(held).items)

/* ----------------------------------------------------------- one import */

typedef struct import_scene import_scene;

/* What a read or a step of processing works in: failing jumps back to
 * where it started, and everything made is in its arenas. */
typedef struct import_context {
    jmp_buf jump;
    arena *keep;      /* lives with the scene */
    arena *scratch;   /* freed when the step ends */
    import_scene *scene;
} import_context;

#if FX_COMPILER_GNU
__attribute__((noreturn))
#endif
void import_fail(import_context *context, fx_import_status status);
void *import_alloc(import_context *context, size_t size);
void *import_zalloc(import_context *context, size_t size);
void *import_scratch(import_context *context, size_t size);
void import_note(import_context *context, const char *format, ...);

#define KEEP_ARRAY(context, type, count) ((type *)import_alloc((context), sizeof(type) * (size_t)(count)))
#define KEEP_ZARRAY(context, type, count) ((type *)import_zalloc((context), sizeof(type) * (size_t)(count)))
#define SCRATCH_ARRAY(context, type, count) ((type *)import_scratch((context), sizeof(type) * (size_t)(count)))

/* The scene as the core holds it: what callers see first. */
struct import_scene {
    fx_import_scene scene;
    arena memory;
    fx_import_options options;
    list notes;
    arena *mesh_memory;       /* one each, for what is made per mesh on any thread */
    arena *image_memory;
    uint8_t *mesh_done;       /* fx_import_flag bits made already */
    uint8_t *image_done;
    fx_import_avatar *avatar; /* the avatar, writable for its head */
};

/* What the scene is made of, writable while it is read. */
#define SCENE_NODES(held) ((fx_import_node *)(held)->scene.nodes)
#define SCENE_MESHES(held) ((fx_import_mesh *)(held)->scene.meshes)
#define SCENE_MATERIALS(held) ((fx_import_material *)(held)->scene.materials)
#define SCENE_IMAGES(held) ((fx_import_image *)(held)->scene.images)

/* The readers: each fills the scene from the bytes, or fails. */
void gltf_read(import_context *context, const uint8_t *bytes, size_t size);
void fbx_read(import_context *context, const uint8_t *bytes, size_t size);

/* After any reader: the skins' bones, the meshes' bounds and their
 * pictures' usages. */
void scene_finish(import_context *context);

/* Made per mesh and per picture. */
void meshlets_build(import_context *context, fx_import_mesh *mesh, bool cluster_lod);
void toon_mesh(import_context *context, uint32_t mesh_index);
void toon_finish(import_context *context);
void image_process(import_context *context, fx_import_image *image, uint32_t flags, uint32_t max_size);

/* Fetching what a model names beside it, copied into `into`: a picture
 * into the scene's memory, where it is kept, and a buffer into scratch. */
const uint8_t *import_fetch(import_context *context, arena *into, const char *uri, size_t *size);

/* zlib's deflate read into exactly `output_size` bytes: false where it is
 * broken or comes to another size. */
bool inflate_zlib(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size);

/* ----------------------------------------------------------------- numbers */

#define PI_F 3.14159265358979323846f

static inline float clampf(float value, float low, float high) { return value < low ? low : value > high ? high : value; }
static inline float minf(float first, float second) { return first < second ? first : second; }
static inline float maxf(float first, float second) { return first > second ? first : second; }
static inline uint32_t min_u32(uint32_t first, uint32_t second) { return first < second ? first : second; }
static inline uint32_t max_u32(uint32_t first, uint32_t second) { return first > second ? first : second; }

typedef struct vec3 { float x, y, z; } vec3;
typedef struct quat { float x, y, z, w; } quat;
/* Column-major, as glTF writes one: element [column * 4 + row]. */
typedef struct mat4 { float m[16]; } mat4;

static inline vec3 v3(float x, float y, float z) { vec3 out = { x, y, z }; return out; }
static inline vec3 v3_load(const float *from) { return v3(from[0], from[1], from[2]); }
static inline void v3_store(vec3 value, float *into) { into[0] = value.x; into[1] = value.y; into[2] = value.z; }
static inline vec3 v3_add(vec3 first, vec3 second) { return v3(first.x + second.x, first.y + second.y, first.z + second.z); }
static inline vec3 v3_sub(vec3 first, vec3 second) { return v3(first.x - second.x, first.y - second.y, first.z - second.z); }
static inline vec3 v3_scale(vec3 value, float by) { return v3(value.x * by, value.y * by, value.z * by); }
static inline vec3 v3_mul(vec3 first, vec3 second) { return v3(first.x * second.x, first.y * second.y, first.z * second.z); }
static inline float v3_dot(vec3 first, vec3 second) { return first.x * second.x + first.y * second.y + first.z * second.z; }
static inline vec3 v3_cross(vec3 first, vec3 second)
{
    return v3(first.y * second.z - first.z * second.y, first.z * second.x - first.x * second.z, first.x * second.y - first.y * second.x);
}
static inline float v3_length(vec3 value) { return sqrtf(v3_dot(value, value)); }
static inline vec3 v3_min(vec3 first, vec3 second) { return v3(minf(first.x, second.x), minf(first.y, second.y), minf(first.z, second.z)); }
static inline vec3 v3_max(vec3 first, vec3 second) { return v3(maxf(first.x, second.x), maxf(first.y, second.y), maxf(first.z, second.z)); }
/* One long, or `fallback` for one too short to say a way. */
static inline vec3 v3_norm_or(vec3 value, vec3 fallback)
{
    float length = v3_length(value);
    return length > 1e-20f ? v3_scale(value, 1.0f / length) : fallback;
}

quat quat_norm(quat value);
quat quat_mul(quat first, quat second);
vec3 quat_rotate(quat turn, vec3 value);
quat quat_from_mat3(const float *columns3x3);

mat4 mat4_identity(void);
mat4 mat4_mul(mat4 first, mat4 second);
mat4 mat4_from_trs(vec3 translation, quat rotation, vec3 scale);
bool mat4_invert(mat4 value, mat4 *out);
vec3 mat4_point(mat4 matrix, vec3 point);
vec3 mat4_direction(mat4 matrix, vec3 direction);
/* Into a place, a turn and a size; a matrix that shears is taken as near as
 * the three come. */
void mat4_decompose(mat4 matrix, vec3 *translation, quat *rotation, vec3 *scale);

/* sRGB as the screen shows it, to linear light. */
float srgb_to_linear(float value);

/* ------------------------------------------------------------------- JSON */

typedef enum json_kind {
    JSON_NULL = 0, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT
} json_kind;

typedef struct json_member json_member;

typedef struct json_value {
    uint8_t kind;
    uint32_t count;         /* an array's items, an object's members, a string's bytes */
    union {
        double number;
        const char *text;   /* NUL-terminated, unescaped */
        struct json_value *items;
        json_member *members;
    } as;
    const char *source;     /* where it is in the document, for keeping it as text */
    uint32_t source_length;
} json_value;

struct json_member {
    const char *key;
    uint32_t key_length;
    json_value value;
};

/* A number as JSON writes one, from *cursor up to `end`: exact to fifteen
 * digits, within an ulp to nineteen, strtod's past that. *cursor moves past it. */
bool text_number(const char **cursor, const char *end, double *out);

/* The document read into `memory`; NULL where it is no JSON. Strings point
 * into `text` where they hold no escape: it must outlive the document. */
json_value *json_parse(arena *memory, const char *text, size_t length);

extern const json_value json_null_value;
const json_value *json_get(const json_value *object, const char *key);
const json_value *json_at(const json_value *array, uint32_t index);
static inline bool json_is(const json_value *value) { return value->kind != JSON_NULL; }
/* The value as a number, a whole number, a string or a bool, or `fallback`
 * where it is none: a whole number must be whole and in range. */
float json_float(const json_value *value, float fallback);
bool json_uint(const json_value *value, uint32_t *out);
bool json_int(const json_value *value, int64_t *out);
int32_t json_index(const json_value *value); /* a whole number from 0, or FX_IMPORT_NONE */
const char *json_string(const json_value *value, const char *fallback);
bool json_bool(const json_value *value, bool fallback);
bool json_text_is(const json_value *value, const char *text);
/* Up to `count` numbers of an array into `out`; the rest left as they were. */
void json_floats(const json_value *value, float *out, uint32_t count);

/* -------------------------------------------------------------- glTF, VRM */

/* A glTF's document, as VRM's reader reads it beside the glTF reader. */
typedef struct gltf_document {
    const json_value *root;
    const json_value *textures;
    const json_value *samplers;
    const json_value *materials;
} gltf_document;

/* A textureInfo's picture: `{ "index": n, "texCoord": n, "extensions": ... }`. */
fx_import_texture_ref gltf_texture_ref(const gltf_document *document, const json_value *info);
/* The picture texture `index` shows, with its sampler. */
fx_import_texture_ref gltf_texture_at(const gltf_document *document, int32_t index);
fx_import_texture_ref no_texture(void);
/* The file's extras and extensions of one object, as JSON text, or NULL. */
const char *gltf_extras(import_context *context, const json_value *object);

/* An avatar, a .vrma's mapping, and each material's MToon. */
void vrm_read(import_context *context, const gltf_document *document);

/* VRM's names: a person's bones and expressions as 1.0 spells them,
 * leftUpperArm and blinkLeft, and how the bones hang from each other. */
extern const char *const human_bone_names[FX_HUMAN_BONE_COUNT];
extern const char *const preset_names[FX_PRESET_COUNT];
int32_t human_bone_parent(uint32_t bone);
/* By VRM's spelling or the engine's, left_upper_arm; FX_IMPORT_NONE for none. */
int32_t human_bone_named(const char *name);
int32_t preset_named(const char *name);

/* Every length times `factor`: places, morphs, bind matrices, animations,
 * cameras, lights and an avatar's. */
void scene_rescale(import_context *context, float factor);

/* -------------------------------------------------------------- the meshes */

/* A mesh while it is being made: what fx_import_mesh will point at. */
typedef struct mesh_build {
    uint32_t vertex_count;
    uint32_t index_count;
    float *positions;
    float *normals;
    float *tangents;
    float *uv0;
    float *uv1;
    float *colors;
    uint16_t *joints;
    float *weights;
    uint32_t *indices;
} mesh_build;

/* Each vertex's tangent from its triangles' positions and first
 * coordinates, for the vertices from `first_vertex` on that the indices
 * from `first_index` on name. Where the coordinates say nothing, any way
 * square to the normal. */
void mesh_tangents(mesh_build *mesh, uint32_t first_vertex, uint32_t first_index);

/* Weights made to sum to one: all on the first bone where they sum to nothing. */
void normalize_weights(float *weights);

#endif
