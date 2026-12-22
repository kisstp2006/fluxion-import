/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* glTF 2.0 - a .glb, or a .gltf with the files it names beside it - read
 * into the scene: its meshes (triangles, strips and fans, normals worked
 * out flat where there are none, tangents where there are none), its
 * materials with the Khronos extensions, its pictures as stored, its nodes,
 * cameras, lights, skins and animations, morph targets with their names
 * and weights, and accessors made whole where they are sparse. What is left
 * out - lines, points, a morph target's tangents, morphs past
 * MAX_MORPHS - is said in the scene's notes. A VRM's avatar is read from
 * the same document by import_vrm.c. */

#include "import_internal.h"

enum {
    GLB_HEADER = 12,
    GLB_CHUNK_HEADER = 8,
    GLB_JSON = 0x4E4F534A,
    GLB_BIN = 0x004E4942,
    MODE_TRIANGLES = 4,
    MODE_STRIP = 5,
    MODE_FAN = 6,
    COMPONENT_BYTE = 5120,
    COMPONENT_UNSIGNED_BYTE = 5121,
    COMPONENT_SHORT = 5122,
    COMPONENT_UNSIGNED_SHORT = 5123,
    COMPONENT_UNSIGNED_INT = 5125,
    COMPONENT_FLOAT = 5126,
    FILTER_NEAREST = 9728,
    FILTER_NEAREST_MIPMAP_NEAREST = 9984,
    FILTER_NEAREST_MIPMAP_LINEAR = 9986,
    WRAP_CLAMP = 33071,
    WRAP_MIRROR = 33648,
    /* What a mesh may have, as the engine's MorphWeights3D has room for. */
    MAX_MORPHS = 128,
    /* The most bytes an accessor made whole may take: past it, a mistake. */
    FILLED_LIMIT = 256 * 1024 * 1024
};

#define MOVED_AT_ALL 1e-7f

static const char *const understood[] = {
    "KHR_texture_transform", "KHR_materials_emissive_strength", "KHR_materials_unlit", "KHR_materials_ior",
    "KHR_materials_specular", "KHR_materials_clearcoat", "KHR_materials_anisotropy", "KHR_materials_sheen",
    "KHR_materials_transmission", "KHR_materials_volume", "KHR_materials_iridescence", "KHR_materials_dispersion",
    "KHR_lights_punctual", "KHR_mesh_quantization", "VRM", "VRMC_vrm", "VRMC_springBone", "VRMC_node_constraint",
    "VRMC_materials_mtoon", "VRMC_vrm_animation",
};

typedef struct reader {
    import_context *context;
    gltf_document document;
    const json_value *accessors;
    const json_value *views;
    const uint8_t **buffers;
    uint64_t *buffer_sizes;
    uint32_t buffer_count;
    const uint8_t **filled;   /* each accessor made whole, where it had to be */
} reader;

/* An accessor as its bytes and how to read them. */
typedef struct view {
    const uint8_t *bytes;
    uint32_t count;
    uint32_t components;
    uint32_t component;
    bool normalized;
    size_t stride;
} view;

static void bad(reader *reading) { import_fail(reading->context, FX_IMPORT_BAD_MODEL); }

static uint32_t read_u32(const uint8_t *at) { return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24; }

static size_t component_size(uint32_t kind)
{
    switch (kind) {
    case COMPONENT_BYTE: case COMPONENT_UNSIGNED_BYTE: return 1;
    case COMPONENT_SHORT: case COMPONENT_UNSIGNED_SHORT: return 2;
    case COMPONENT_UNSIGNED_INT: case COMPONENT_FLOAT: return 4;
    default: return 0;
    }
}

static uint32_t components_of(const json_value *accessor)
{
    const char *kind = json_string(json_get(accessor, "type"), "SCALAR");
    if (strcmp(kind, "SCALAR") == 0) return 1;
    if (strcmp(kind, "VEC2") == 0) return 2;
    if (strcmp(kind, "VEC3") == 0) return 3;
    if (strcmp(kind, "VEC4") == 0) return 4;
    if (strcmp(kind, "MAT2") == 0) return 4;
    if (strcmp(kind, "MAT3") == 0) return 9;
    if (strcmp(kind, "MAT4") == 0) return 16;
    return 0;
}

/* Item `item`'s component `component` as a number: a normalized integer made
 * nought to one, or minus one to one. */
static float view_float(const view *held, size_t item, uint32_t component)
{
    const uint8_t *at = held->bytes + item * held->stride + component * component_size(held->component);
    switch (held->component) {
    case COMPONENT_FLOAT: {
        float value;
        memcpy(&value, at, sizeof value);
        return value;
    }
    case COMPONENT_UNSIGNED_BYTE: return held->normalized ? at[0] / 255.0f : (float)at[0];
    case COMPONENT_BYTE: return held->normalized ? maxf((int8_t)at[0] / 127.0f, -1.0f) : (float)(int8_t)at[0];
    case COMPONENT_UNSIGNED_SHORT: {
        uint16_t value = (uint16_t)(at[0] | at[1] << 8);
        return held->normalized ? value / 65535.0f : (float)value;
    }
    case COMPONENT_SHORT: {
        int16_t value = (int16_t)(at[0] | at[1] << 8);
        return held->normalized ? maxf(value / 32767.0f, -1.0f) : (float)value;
    }
    case COMPONENT_UNSIGNED_INT: return (float)read_u32(at);
    default: return 0;
    }
}

/* Item `item`'s first three components: a place, a normal, a move. Read
 * straight where they are floats, as nearly every file has them. */
static void view_vec3(const view *held, size_t item, float *out)
{
    if (held->component == COMPONENT_FLOAT) {
        memcpy(out, held->bytes + item * held->stride, sizeof(float) * 3);
        return;
    }
    for (uint32_t axis = 0; axis < 3; axis++) out[axis] = view_float(held, item, axis);
}

/* Item `item`'s component as a whole number: an index, a vertex's bone. */
static uint32_t view_uint(const view *held, size_t item, uint32_t component)
{
    const uint8_t *at = held->bytes + item * held->stride + component * component_size(held->component);
    switch (held->component) {
    case COMPONENT_UNSIGNED_BYTE: return at[0];
    case COMPONENT_UNSIGNED_SHORT: return (uint32_t)(at[0] | at[1] << 8);
    case COMPONENT_UNSIGNED_INT: return read_u32(at);
    default: return 0;
    }
}

/* A buffer view's bytes. */
static const uint8_t *view_bytes(reader *reading, int32_t index, uint64_t *length)
{
    const json_value *given = json_at(reading->views, (uint32_t)index);
    if (index < 0 || !json_is(given)) bad(reading);
    uint32_t buffer = 0;
    json_uint(json_get(given, "buffer"), &buffer);
    if (buffer >= reading->buffer_count) bad(reading);
    int64_t offset = 0, size = 0;
    json_int(json_get(given, "byteOffset"), &offset);
    json_int(json_get(given, "byteLength"), &size);
    if (offset < 0 || size < 0 || (uint64_t)offset + (uint64_t)size > reading->buffer_sizes[buffer]) bad(reading);
    *length = (uint64_t)size;
    return reading->buffers[buffer] + offset;
}

/* An accessor as it lies in its buffer view. */
static view laid_out(reader *reading, const json_value *accessor)
{
    view out;
    memset(&out, 0, sizeof out);
    out.components = components_of(accessor);
    json_uint(json_get(accessor, "componentType"), &out.component);
    size_t size = component_size(out.component);
    if (out.components == 0 || size == 0) bad(reading);
    out.normalized = json_bool(json_get(accessor, "normalized"), false);
    json_uint(json_get(accessor, "count"), &out.count);
    int32_t view_index = json_index(json_get(accessor, "bufferView"));
    uint64_t length;
    const uint8_t *bytes = view_bytes(reading, view_index, &length);
    uint32_t stride = 0;
    json_uint(json_get(json_at(reading->views, (uint32_t)view_index), "byteStride"), &stride);
    out.stride = stride > 0 ? stride : out.components * size;
    int64_t offset = 0;
    json_int(json_get(accessor, "byteOffset"), &offset);
    if (out.count == 0) {
        out.bytes = bytes;
        return out;
    }
    if (offset < 0 || (uint64_t)offset > length) bad(reading);
    uint64_t needed = (uint64_t)offset + (uint64_t)(out.count - 1) * out.stride + out.components * size;
    if (needed > length) bad(reading);
    out.bytes = bytes + offset;
    return out;
}

/* `count` items of `size` bytes one after another from `offset` into buffer view `index`. */
static const uint8_t *tight_bytes(reader *reading, int32_t index, int64_t offset, uint32_t count, size_t size)
{
    uint64_t length;
    const uint8_t *bytes = view_bytes(reading, index, &length);
    if (offset < 0 || (uint64_t)offset > length || (uint64_t)count * size > length - (uint64_t)offset) bad(reading);
    return bytes + offset;
}

/* The accessor `index`: where it lies, or made whole first where it is
 * sparse or has no buffer view. */
static view view_of(reader *reading, int32_t index)
{
    const json_value *accessor = json_at(reading->accessors, (uint32_t)index);
    if (index < 0 || !json_is(accessor)) bad(reading);
    const json_value *sparse = json_get(accessor, "sparse");
    bool has_view = json_is(json_get(accessor, "bufferView"));
    if (!json_is(sparse) && has_view) return laid_out(reading, accessor);
    view out;
    memset(&out, 0, sizeof out);
    out.components = components_of(accessor);
    json_uint(json_get(accessor, "componentType"), &out.component);
    out.normalized = json_bool(json_get(accessor, "normalized"), false);
    json_uint(json_get(accessor, "count"), &out.count);
    size_t item = out.components * component_size(out.component);
    if (item == 0) bad(reading);
    out.stride = item;
    if (reading->filled[index] != NULL) {
        out.bytes = reading->filled[index];
        return out;
    }
    uint64_t total = (uint64_t)out.count * item;
    if (total > FILLED_LIMIT) bad(reading);
    uint8_t *bytes = import_scratch(reading->context, (size_t)total);
    memset(bytes, 0, (size_t)total);
    if (has_view) {
        view base = laid_out(reading, accessor);
        for (uint32_t at = 0; at < out.count; at++) memcpy(bytes + at * item, base.bytes + at * base.stride, item);
    }
    if (json_is(sparse)) {
        uint32_t count = 0, index_kind = 0;
        json_uint(json_get(sparse, "count"), &count);
        const json_value *indices = json_get(sparse, "indices");
        const json_value *values = json_get(sparse, "values");
        json_uint(json_get(indices, "componentType"), &index_kind);
        if (index_kind != COMPONENT_UNSIGNED_BYTE && index_kind != COMPONENT_UNSIGNED_SHORT && index_kind != COMPONENT_UNSIGNED_INT) bad(reading);
        size_t index_size = component_size(index_kind);
        int64_t index_offset = 0, value_offset = 0;
        json_int(json_get(indices, "byteOffset"), &index_offset);
        json_int(json_get(values, "byteOffset"), &value_offset);
        view where = { tight_bytes(reading, json_index(json_get(indices, "bufferView")), index_offset, count, index_size), count, 1, index_kind,
                       false, index_size };
        const uint8_t *given = tight_bytes(reading, json_index(json_get(values, "bufferView")), value_offset, count, item);
        for (uint32_t at = 0; at < count; at++) {
            uint32_t target = view_uint(&where, at, 0);
            if (target >= out.count) bad(reading);
            memcpy(bytes + (size_t)target * item, given + (size_t)at * item, item);
        }
    }
    reading->filled[index] = bytes;
    out.bytes = bytes;
    return out;
}

/* ------------------------------------------------------------ files, URIs */

static int base64_digit(char digit)
{
    if (digit >= 'A' && digit <= 'Z') return digit - 'A';
    if (digit >= 'a' && digit <= 'z') return digit - 'a' + 26;
    if (digit >= '0' && digit <= '9') return digit - '0' + 52;
    if (digit == '+' || digit == '-') return 62;
    if (digit == '/' || digit == '_') return 63;
    return -1;
}

/* A data URI's bytes into `memory`; NULL for one that is not base64. */
static const uint8_t *data_uri(reader *reading, arena *memory, const char *uri, uint64_t *size)
{
    const char *comma = strchr(uri, ',');
    if (comma == NULL || comma - uri < 7 || memcmp(comma - 7, ";base64", 7) != 0) bad(reading);
    const char *coded = comma + 1;
    size_t length = strlen(coded);
    uint8_t *out = arena_alloc(memory, length / 4 * 3 + 3);
    if (out == NULL) import_fail(reading->context, FX_IMPORT_OUT_OF_MEMORY);
    uint32_t bits = 0, held = 0;
    size_t written = 0;
    for (size_t at = 0; at < length && coded[at] != '='; at++) {
        int digit = base64_digit(coded[at]);
        if (digit < 0) bad(reading);
        bits = bits << 6 | (uint32_t)digit;
        held += 6;
        if (held >= 8) {
            held -= 8;
            out[written++] = (uint8_t)(bits >> held);
        }
    }
    *size = written;
    return out;
}

static int hex_digit(char digit)
{
    if (digit >= '0' && digit <= '9') return digit - '0';
    if ((digit | 0x20) >= 'a' && (digit | 0x20) <= 'f') return (digit | 0x20) - 'a' + 10;
    return -1;
}

/* `%20` and the like made what they are. */
static char *percent_decoded(import_context *context, const char *uri)
{
    size_t length = strlen(uri);
    char *out = import_scratch(context, length + 1);
    size_t written = 0;
    for (size_t at = 0; at < length; at++) {
        if (uri[at] == '%' && at + 2 < length + 1 && hex_digit(uri[at + 1]) >= 0 && hex_digit(uri[at + 2]) >= 0) {
            out[written++] = (char)(hex_digit(uri[at + 1]) << 4 | hex_digit(uri[at + 2]));
            at += 2;
            continue;
        }
        out[written++] = uri[at];
    }
    out[written] = 0;
    return out;
}

/* ---------------------------------------------------------------- materials */

fx_import_texture_ref no_texture(void)
{
    fx_import_texture_ref out;
    memset(&out, 0, sizeof out);
    out.image = FX_IMPORT_NONE;
    out.scale[0] = out.scale[1] = 1.0f;
    return out;
}

fx_import_texture_ref gltf_texture_at(const gltf_document *document, int32_t index)
{
    fx_import_texture_ref out = no_texture();
    const json_value *texture = json_at(document->textures, (uint32_t)index);
    if (index < 0 || !json_is(texture)) return out;
    out.image = json_index(json_get(texture, "source"));
    if (out.image >= 0 && !json_is(json_at(json_get(document->root, "images"), (uint32_t)out.image))) out.image = FX_IMPORT_NONE;
    int32_t sampler_index = json_index(json_get(texture, "sampler"));
    const json_value *sampler = sampler_index >= 0 ? json_at(document->samplers, (uint32_t)sampler_index) : &json_null_value;
    uint32_t mag = 0, min = 0, wrap_s = 0, wrap_t = 0;
    json_uint(json_get(sampler, "magFilter"), &mag);
    json_uint(json_get(sampler, "minFilter"), &min);
    json_uint(json_get(sampler, "wrapS"), &wrap_s);
    json_uint(json_get(sampler, "wrapT"), &wrap_t);
    if (mag == FILTER_NEAREST) out.sampler |= FX_IMPORT_SAMPLER_MAG_NEAREST;
    if (min == FILTER_NEAREST || min == FILTER_NEAREST_MIPMAP_NEAREST || min == FILTER_NEAREST_MIPMAP_LINEAR) out.sampler |= FX_IMPORT_SAMPLER_MIN_NEAREST;
    if (min == FILTER_NEAREST || min == FILTER_NEAREST + 1) out.sampler |= FX_IMPORT_SAMPLER_NO_MIPS;
    if (wrap_s == WRAP_CLAMP) out.sampler |= FX_IMPORT_SAMPLER_CLAMP_U;
    if (wrap_t == WRAP_CLAMP) out.sampler |= FX_IMPORT_SAMPLER_CLAMP_V;
    if (wrap_s == WRAP_MIRROR) out.sampler |= FX_IMPORT_SAMPLER_MIRROR_U;
    if (wrap_t == WRAP_MIRROR) out.sampler |= FX_IMPORT_SAMPLER_MIRROR_V;
    return out;
}

fx_import_texture_ref gltf_texture_ref(const gltf_document *document, const json_value *info)
{
    if (!json_is(info)) return no_texture();
    fx_import_texture_ref out = gltf_texture_at(document, json_index(json_get(info, "index")));
    json_uint(json_get(info, "texCoord"), &out.uv_set);
    const json_value *moved = json_get(json_get(info, "extensions"), "KHR_texture_transform");
    if (json_is(moved)) {
        json_floats(json_get(moved, "offset"), out.offset, 2);
        json_floats(json_get(moved, "scale"), out.scale, 2);
        out.rotation = json_float(json_get(moved, "rotation"), 0);
        json_uint(json_get(moved, "texCoord"), &out.uv_set);
    }
    return out;
}

const char *gltf_extras(import_context *context, const json_value *object)
{
    const json_value *extensions = json_get(object, "extensions");
    const json_value *extras = json_get(object, "extras");
    if (!json_is(extensions) && !json_is(extras)) return NULL;
    const char *empty = "null";
    return arena_format(context->keep, "{\"extensions\":%.*s,\"extras\":%.*s}",
                        json_is(extensions) ? (int)extensions->source_length : 4, json_is(extensions) ? extensions->source : empty,
                        json_is(extras) ? (int)extras->source_length : 4, json_is(extras) ? extras->source : empty);
}

static void read_material(reader *reading, const json_value *given, uint32_t index, fx_import_material *out)
{
    const gltf_document *document = &reading->document;
    const json_value *pbr = json_get(given, "pbrMetallicRoughness");
    const json_value *extended = json_get(given, "extensions");
    const char *name = json_string(json_get(given, "name"), "");
    out->name = name[0] != 0 ? arena_text(reading->context->keep, name, strlen(name)) : arena_format(reading->context->keep, "Material %u", index);
    out->base_color[0] = out->base_color[1] = out->base_color[2] = out->base_color[3] = 1;
    json_floats(json_get(pbr, "baseColorFactor"), out->base_color, 4);
    out->base_color_texture = gltf_texture_ref(document, json_get(pbr, "baseColorTexture"));
    out->metallic = json_float(json_get(pbr, "metallicFactor"), 1);
    out->roughness = json_float(json_get(pbr, "roughnessFactor"), 1);
    out->metallic_roughness_texture = gltf_texture_ref(document, json_get(pbr, "metallicRoughnessTexture"));
    out->normal_texture = gltf_texture_ref(document, json_get(given, "normalTexture"));
    out->normal_scale = json_float(json_get(json_get(given, "normalTexture"), "scale"), 1);
    out->occlusion_texture = gltf_texture_ref(document, json_get(given, "occlusionTexture"));
    out->occlusion_strength = json_float(json_get(json_get(given, "occlusionTexture"), "strength"), 1);
    json_floats(json_get(given, "emissiveFactor"), out->emissive, 3);
    out->emissive_texture = gltf_texture_ref(document, json_get(given, "emissiveTexture"));
    out->emissive_strength = 1;
    const char *alpha = json_string(json_get(given, "alphaMode"), "OPAQUE");
    out->alpha_mode = strcmp(alpha, "BLEND") == 0 ? FX_IMPORT_ALPHA_BLEND : strcmp(alpha, "MASK") == 0 ? FX_IMPORT_ALPHA_MASK : FX_IMPORT_ALPHA_OPAQUE;
    out->alpha_cutoff = json_float(json_get(given, "alphaCutoff"), 0.5f);
    out->double_sided = json_bool(json_get(given, "doubleSided"), false);
    out->ior = 1.5f;
    out->specular = 1;
    out->specular_color[0] = out->specular_color[1] = out->specular_color[2] = 1;
    out->attenuation_color[0] = out->attenuation_color[1] = out->attenuation_color[2] = 1;
    out->iridescence_ior = 1.3f;
    out->iridescence_thickness_min = 100;
    out->iridescence_thickness_max = 400;
    fx_import_texture_ref *none_refs[] = {
        &out->specular_texture, &out->specular_color_texture, &out->clearcoat_texture, &out->clearcoat_roughness_texture,
        &out->clearcoat_normal_texture, &out->sheen_color_texture, &out->sheen_roughness_texture, &out->transmission_texture,
        &out->thickness_texture, &out->iridescence_texture, &out->iridescence_thickness_texture, &out->anisotropy_texture,
    };
    for (size_t at = 0; at < sizeof none_refs / sizeof none_refs[0]; at++) *none_refs[at] = no_texture();
    const json_value *held;
    if (json_is(held = json_get(extended, "KHR_materials_unlit"))) out->extensions |= FX_IMPORT_MATERIAL_UNLIT;
    if (json_is(held = json_get(extended, "KHR_materials_emissive_strength"))) {
        out->extensions |= FX_IMPORT_MATERIAL_EMISSIVE_STRENGTH;
        out->emissive_strength = json_float(json_get(held, "emissiveStrength"), 1);
    }
    if (json_is(held = json_get(extended, "KHR_materials_ior"))) {
        out->extensions |= FX_IMPORT_MATERIAL_IOR;
        out->ior = json_float(json_get(held, "ior"), 1.5f);
    }
    if (json_is(held = json_get(extended, "KHR_materials_specular"))) {
        out->extensions |= FX_IMPORT_MATERIAL_SPECULAR;
        out->specular = json_float(json_get(held, "specularFactor"), 1);
        json_floats(json_get(held, "specularColorFactor"), out->specular_color, 3);
        out->specular_texture = gltf_texture_ref(document, json_get(held, "specularTexture"));
        out->specular_color_texture = gltf_texture_ref(document, json_get(held, "specularColorTexture"));
    }
    if (json_is(held = json_get(extended, "KHR_materials_clearcoat"))) {
        out->extensions |= FX_IMPORT_MATERIAL_CLEARCOAT;
        out->clearcoat = json_float(json_get(held, "clearcoatFactor"), 0);
        out->clearcoat_roughness = json_float(json_get(held, "clearcoatRoughnessFactor"), 0);
        out->clearcoat_texture = gltf_texture_ref(document, json_get(held, "clearcoatTexture"));
        out->clearcoat_roughness_texture = gltf_texture_ref(document, json_get(held, "clearcoatRoughnessTexture"));
        out->clearcoat_normal_texture = gltf_texture_ref(document, json_get(held, "clearcoatNormalTexture"));
    }
    if (json_is(held = json_get(extended, "KHR_materials_sheen"))) {
        out->extensions |= FX_IMPORT_MATERIAL_SHEEN;
        json_floats(json_get(held, "sheenColorFactor"), out->sheen_color, 3);
        out->sheen_roughness = json_float(json_get(held, "sheenRoughnessFactor"), 0);
        out->sheen_color_texture = gltf_texture_ref(document, json_get(held, "sheenColorTexture"));
        out->sheen_roughness_texture = gltf_texture_ref(document, json_get(held, "sheenRoughnessTexture"));
    }
    if (json_is(held = json_get(extended, "KHR_materials_transmission"))) {
        out->extensions |= FX_IMPORT_MATERIAL_TRANSMISSION;
        out->transmission = json_float(json_get(held, "transmissionFactor"), 0);
        out->transmission_texture = gltf_texture_ref(document, json_get(held, "transmissionTexture"));
    }
    if (json_is(held = json_get(extended, "KHR_materials_volume"))) {
        out->extensions |= FX_IMPORT_MATERIAL_VOLUME;
        out->thickness = json_float(json_get(held, "thicknessFactor"), 0);
        out->thickness_texture = gltf_texture_ref(document, json_get(held, "thicknessTexture"));
        out->attenuation_distance = json_float(json_get(held, "attenuationDistance"), 0);
        json_floats(json_get(held, "attenuationColor"), out->attenuation_color, 3);
    }
    if (json_is(held = json_get(extended, "KHR_materials_iridescence"))) {
        out->extensions |= FX_IMPORT_MATERIAL_IRIDESCENCE;
        out->iridescence = json_float(json_get(held, "iridescenceFactor"), 0);
        out->iridescence_ior = json_float(json_get(held, "iridescenceIor"), 1.3f);
        out->iridescence_thickness_min = json_float(json_get(held, "iridescenceThicknessMinimum"), 100);
        out->iridescence_thickness_max = json_float(json_get(held, "iridescenceThicknessMaximum"), 400);
        out->iridescence_texture = gltf_texture_ref(document, json_get(held, "iridescenceTexture"));
        out->iridescence_thickness_texture = gltf_texture_ref(document, json_get(held, "iridescenceThicknessTexture"));
    }
    if (json_is(held = json_get(extended, "KHR_materials_anisotropy"))) {
        out->extensions |= FX_IMPORT_MATERIAL_ANISOTROPY;
        out->anisotropy = json_float(json_get(held, "anisotropyStrength"), 0);
        out->anisotropy_rotation = json_float(json_get(held, "anisotropyRotation"), 0);
        out->anisotropy_texture = gltf_texture_ref(document, json_get(held, "anisotropyTexture"));
    }
    if (json_is(held = json_get(extended, "KHR_materials_dispersion"))) {
        out->extensions |= FX_IMPORT_MATERIAL_DISPERSION;
        out->dispersion = json_float(json_get(held, "dispersion"), 0);
    }
    out->extras = gltf_extras(reading->context, given);
}

/* ------------------------------------------------------------------ meshes */

/* How many vertices and indices a primitive makes, or none for one not read. */
static bool primitive_size(reader *reading, const json_value *primitive, uint32_t *vertices, uint32_t *indices)
{
    uint32_t mode = MODE_TRIANGLES;
    json_uint(json_get(primitive, "mode"), &mode);
    const json_value *attributes = json_get(primitive, "attributes");
    int32_t positions = json_index(json_get(attributes, "POSITION"));
    if (mode < MODE_TRIANGLES || mode > MODE_FAN || positions < 0) return false;
    uint32_t count = view_of(reading, positions).count;
    int32_t index_accessor = json_index(json_get(primitive, "indices"));
    uint32_t corners = index_accessor >= 0 ? view_of(reading, index_accessor).count : count;
    uint32_t made = mode == MODE_TRIANGLES ? corners - corners % 3 : corners >= 3 ? (corners - 2) * 3 : 0;
    *indices = made;
    /* With no normals each corner is a vertex of its own, facing its triangle's way. */
    *vertices = json_is(json_get(attributes, "NORMAL")) ? count : made;
    return true;
}

typedef struct morph_list {
    list deltas;
} morph_list;

static void read_mesh(reader *reading, const json_value *given, uint32_t index, fx_import_mesh *out)
{
    import_context *context = reading->context;
    const json_value *primitives = json_get(given, "primitives");
    const char *name = json_string(json_get(given, "name"), "");
    out->name = name[0] != 0 ? arena_text(context->keep, name, strlen(name)) : arena_format(context->keep, "Mesh %u", index);
    out->extras = gltf_extras(context, given);

    /* Its morphs: as many as its first part has targets, which each part must have as many of. */
    uint32_t all_targets = primitives->count > 0 ? json_get(json_at(primitives, 0), "targets")->count : 0;
    uint32_t morph_count = min_u32(all_targets, MAX_MORPHS);
    if (all_targets > morph_count)
        import_note(context, "the mesh %s has %u morph targets, past the %u a mesh may have", out->name, all_targets, (uint32_t)MAX_MORPHS);
    for (uint32_t part = 0; part < primitives->count; part++)
        if (json_get(json_at(primitives, part), "targets")->count != all_targets) bad(reading);

    uint32_t vertex_total = 0, index_total = 0;
    bool skinned = false, any_second = false, any_color = false;
    for (uint32_t part = 0; part < primitives->count; part++) {
        const json_value *primitive = json_at(primitives, part);
        uint32_t vertices, indices;
        if (!primitive_size(reading, primitive, &vertices, &indices)) continue;
        vertex_total += vertices;
        index_total += indices;
        const json_value *attributes = json_get(primitive, "attributes");
        if (json_is(json_get(attributes, "JOINTS_0")) && json_is(json_get(attributes, "WEIGHTS_0"))) skinned = true;
        if (json_is(json_get(attributes, "TEXCOORD_1"))) any_second = true;
        if (json_is(json_get(attributes, "COLOR_0"))) any_color = true;
    }
    mesh_build mesh;
    memset(&mesh, 0, sizeof mesh);
    mesh.positions = KEEP_ARRAY(context, float, (size_t)vertex_total * 3);
    mesh.normals = KEEP_ARRAY(context, float, (size_t)vertex_total * 3);
    mesh.tangents = KEEP_ARRAY(context, float, (size_t)vertex_total * 4);
    mesh.uv0 = KEEP_ZARRAY(context, float, (size_t)vertex_total * 2);
    mesh.uv1 = any_second ? KEEP_ZARRAY(context, float, (size_t)vertex_total * 2) : NULL;
    mesh.colors = any_color ? KEEP_ARRAY(context, float, (size_t)vertex_total * 4) : NULL;
    mesh.joints = skinned ? KEEP_ZARRAY(context, uint16_t, (size_t)vertex_total * 4) : NULL;
    mesh.weights = skinned ? KEEP_ZARRAY(context, float, (size_t)vertex_total * 4) : NULL;
    mesh.indices = KEEP_ARRAY(context, uint32_t, index_total > 0 ? index_total : 1);
    list surfaces = { 0 };
    morph_list *moves = morph_count > 0 ? SCRATCH_ARRAY(context, morph_list, morph_count) : NULL;
    if (moves != NULL) memset(moves, 0, sizeof(morph_list) * morph_count);
    bool flat_morphs = false, morph_tangents = false, far_bone = false;

    for (uint32_t part = 0; part < primitives->count; part++) {
        const json_value *primitive = json_at(primitives, part);
        uint32_t made_vertices, made_indices;
        if (!primitive_size(reading, primitive, &made_vertices, &made_indices)) continue;
        uint32_t mode = MODE_TRIANGLES;
        json_uint(json_get(primitive, "mode"), &mode);
        const json_value *attributes = json_get(primitive, "attributes");
        view positions = view_of(reading, json_index(json_get(attributes, "POSITION")));
        if (positions.components != 3) bad(reading);
        bool has_normals = json_is(json_get(attributes, "NORMAL"));
        view normals = has_normals ? view_of(reading, json_index(json_get(attributes, "NORMAL"))) : positions;
        bool has_uv0 = json_is(json_get(attributes, "TEXCOORD_0")), has_uv1 = json_is(json_get(attributes, "TEXCOORD_1"));
        bool has_color = json_is(json_get(attributes, "COLOR_0")), has_tangent = json_is(json_get(attributes, "TANGENT"));
        bool has_bones = json_is(json_get(attributes, "JOINTS_0")) && json_is(json_get(attributes, "WEIGHTS_0"));
        view uv0 = has_uv0 ? view_of(reading, json_index(json_get(attributes, "TEXCOORD_0"))) : positions;
        view uv1 = has_uv1 ? view_of(reading, json_index(json_get(attributes, "TEXCOORD_1"))) : positions;
        view colors = has_color ? view_of(reading, json_index(json_get(attributes, "COLOR_0"))) : positions;
        view tangents = has_tangent ? view_of(reading, json_index(json_get(attributes, "TANGENT"))) : positions;
        view joints = has_bones ? view_of(reading, json_index(json_get(attributes, "JOINTS_0"))) : positions;
        view weights = has_bones ? view_of(reading, json_index(json_get(attributes, "WEIGHTS_0"))) : positions;
        if (has_normals && normals.components != 3) bad(reading);

        /* The vertices as the file gives them, at `base`. */
        uint32_t base = mesh.vertex_count;
        uint32_t given_count = positions.count;
        /* For a flat part the shared vertices go past the end, then are made apart. */
        uint32_t at_vertex = base;
        float *shared_positions = mesh.positions, *shared_uv0 = mesh.uv0, *shared_uv1 = mesh.uv1, *shared_colors = mesh.colors;
        uint16_t *shared_joints = mesh.joints;
        float *shared_weights = mesh.weights;
        if (!has_normals) {
            shared_positions = SCRATCH_ARRAY(context, float, (size_t)given_count * 3);
            shared_uv0 = SCRATCH_ARRAY(context, float, (size_t)given_count * 2);
            shared_uv1 = mesh.uv1 != NULL ? SCRATCH_ARRAY(context, float, (size_t)given_count * 2) : NULL;
            shared_colors = mesh.colors != NULL ? SCRATCH_ARRAY(context, float, (size_t)given_count * 4) : NULL;
            shared_joints = mesh.joints != NULL ? SCRATCH_ARRAY(context, uint16_t, (size_t)given_count * 4) : NULL;
            shared_weights = mesh.weights != NULL ? SCRATCH_ARRAY(context, float, (size_t)given_count * 4) : NULL;
            at_vertex = 0;
        }
        for (uint32_t item = 0; item < given_count; item++) {
            uint32_t into = at_vertex + item;
            view_vec3(&positions, item, shared_positions + (size_t)into * 3);
            if (has_normals) {
                float *normal = mesh.normals + (size_t)into * 3;
                if (item < normals.count) view_vec3(&normals, item, normal);
                else normal[0] = 0, normal[1] = 1, normal[2] = 0;
                float *tangent = mesh.tangents + (size_t)into * 4;
                tangent[0] = 1, tangent[1] = 0, tangent[2] = 0, tangent[3] = 1;
                if (has_tangent && item < tangents.count && tangents.components == 4) {
                    for (uint32_t axis = 0; axis < 3; axis++) tangent[axis] = view_float(&tangents, item, axis);
                    tangent[3] = view_float(&tangents, item, 3) < 0 ? -1.0f : 1.0f;
                }
            }
            shared_uv0[into * 2] = has_uv0 && item < uv0.count ? view_float(&uv0, item, 0) : 0;
            shared_uv0[into * 2 + 1] = has_uv0 && item < uv0.count ? view_float(&uv0, item, 1) : 0;
            if (shared_uv1 != NULL) {
                shared_uv1[into * 2] = has_uv1 && item < uv1.count ? view_float(&uv1, item, 0) : 0;
                shared_uv1[into * 2 + 1] = has_uv1 && item < uv1.count ? view_float(&uv1, item, 1) : 0;
            }
            if (shared_colors != NULL) {
                float *color = shared_colors + (size_t)into * 4;
                color[0] = color[1] = color[2] = color[3] = 1;
                if (has_color && item < colors.count)
                    for (uint32_t channel = 0; channel < colors.components && channel < 4; channel++) color[channel] = view_float(&colors, item, channel);
            }
            if (shared_joints != NULL) {
                uint16_t *bones = shared_joints + (size_t)into * 4;
                float *amounts = shared_weights + (size_t)into * 4;
                bones[0] = bones[1] = bones[2] = bones[3] = 0;
                amounts[0] = 1, amounts[1] = amounts[2] = amounts[3] = 0;
                if (has_bones && item < joints.count && item < weights.count) {
                    for (uint32_t slot = 0; slot < 4; slot++) {
                        uint32_t joint = slot < joints.components ? view_uint(&joints, item, slot) : 0;
                        float weight = slot < weights.components ? view_float(&weights, item, slot) : 0;
                        if (joint > UINT16_MAX) {
                            far_bone = true;
                            joint = 0;
                            weight = 0;
                        }
                        bones[slot] = (uint16_t)joint;
                        amounts[slot] = weight;
                    }
                }
                normalize_weights(amounts);
            }
        }

        /* How far each target moves the part's vertices: those it moves at all. */
        if (morph_count > 0 && !has_normals) flat_morphs = true;
        if (morph_count > 0 && has_normals)
            for (uint32_t target = 0; target < morph_count; target++) {
                const json_value *given_target = json_at(json_get(primitive, "targets"), target);
                if (json_is(json_get(given_target, "TANGENT"))) morph_tangents = true;
                bool has_places = json_is(json_get(given_target, "POSITION")), has_turns = json_is(json_get(given_target, "NORMAL"));
                view places = has_places ? view_of(reading, json_index(json_get(given_target, "POSITION"))) : positions;
                view turns = has_turns ? view_of(reading, json_index(json_get(given_target, "NORMAL"))) : positions;
                if ((has_places && places.components != 3) || (has_turns && turns.components != 3)) bad(reading);
                for (uint32_t item = 0; item < given_count; item++) {
                    float place[3] = { 0, 0, 0 }, turn[3] = { 0, 0, 0 };
                    if (has_places && item < places.count) view_vec3(&places, item, place);
                    if (has_turns && item < turns.count) view_vec3(&turns, item, turn);
                    bool moved = false;
                    for (uint32_t axis = 0; axis < 3; axis++) moved = moved || fabsf(place[axis]) > MOVED_AT_ALL || fabsf(turn[axis]) > MOVED_AT_ALL;
                    if (!moved) continue;
                    fx_import_morph_delta *delta = LIST_PUSH(context->scratch, &moves[target].deltas, fx_import_morph_delta);
                    delta->vertex = base + item;
                    memcpy(delta->position, place, sizeof place);
                    memcpy(delta->normal, turn, sizeof turn);
                }
            }

        /* The corners, as triangles. */
        uint32_t first = mesh.index_count;
        int32_t index_accessor = json_index(json_get(primitive, "indices"));
        view given_indices = index_accessor >= 0 ? view_of(reading, index_accessor) : positions;
        uint32_t corner_count = index_accessor >= 0 ? given_indices.count : given_count;
        uint32_t *corners = SCRATCH_ARRAY(context, uint32_t, (size_t)corner_count + 1);
        for (uint32_t corner = 0; corner < corner_count; corner++)
            corners[corner] = index_accessor >= 0 ? view_uint(&given_indices, corner, 0) : corner;
        /* A part with no normals has its triangles in scratch first, then is made flat. */
        uint32_t *into = has_normals ? mesh.indices + first : SCRATCH_ARRAY(context, uint32_t, (size_t)made_indices + 1);
        uint32_t written = 0;
        if (mode == MODE_TRIANGLES) {
            for (uint32_t corner = 0; corner < made_indices; corner++) into[written++] = corners[corner];
        } else if (mode == MODE_STRIP) {
            for (uint32_t corner = 0; corner + 2 < corner_count; corner++) {
                bool even = corner % 2 == 0;
                into[written++] = corners[even ? corner : corner + 1];
                into[written++] = corners[even ? corner + 1 : corner];
                into[written++] = corners[corner + 2];
            }
        } else {
            for (uint32_t corner = 1; corner + 1 < corner_count; corner++) {
                into[written++] = corners[0];
                into[written++] = corners[corner];
                into[written++] = corners[corner + 1];
            }
        }
        for (uint32_t corner = 0; corner < written; corner++)
            if (into[corner] >= given_count) bad(reading);
        if (has_normals) {
            for (uint32_t corner = 0; corner < written; corner++) into[corner] += base;
            mesh.vertex_count += given_count;
        } else {
            /* Made flat, as glTF says it is: each corner a vertex of its own. */
            for (uint32_t corner = 0; corner + 3 <= written; corner += 3) {
                vec3 a = v3_load(shared_positions + into[corner] * 3);
                vec3 b = v3_load(shared_positions + into[corner + 1] * 3);
                vec3 c = v3_load(shared_positions + into[corner + 2] * 3);
                vec3 facing = v3_norm_or(v3_cross(v3_sub(b, a), v3_sub(c, a)), v3(0, 1, 0));
                for (uint32_t at = 0; at < 3; at++) {
                    uint32_t from = into[corner + at];
                    uint32_t vertex = mesh.vertex_count++;
                    memcpy(mesh.positions + vertex * 3, shared_positions + from * 3, sizeof(float) * 3);
                    v3_store(facing, mesh.normals + vertex * 3);
                    memcpy(mesh.uv0 + vertex * 2, shared_uv0 + from * 2, sizeof(float) * 2);
                    if (mesh.uv1 != NULL) memcpy(mesh.uv1 + vertex * 2, shared_uv1 + from * 2, sizeof(float) * 2);
                    if (mesh.colors != NULL) memcpy(mesh.colors + (size_t)vertex * 4, shared_colors + (size_t)from * 4, sizeof(float) * 4);
                    if (mesh.joints != NULL) {
                        memcpy(mesh.joints + (size_t)vertex * 4, shared_joints + (size_t)from * 4, sizeof(uint16_t) * 4);
                        memcpy(mesh.weights + (size_t)vertex * 4, shared_weights + (size_t)from * 4, sizeof(float) * 4);
                    }
                    mesh.indices[first + corner + at] = vertex;
                }
            }
        }
        mesh.index_count = first + written;
        /* Worked out where the file gives none, or the corners were made apart. */
        if (!has_tangent || !has_normals) mesh_tangents(&mesh, base, first);
        if (written == 0) continue;
        fx_import_surface *surface = LIST_PUSH(context->scratch, &surfaces, fx_import_surface);
        surface->first_index = first;
        surface->index_count = written;
        int32_t material = json_index(json_get(primitive, "material"));
        surface->material = material >= 0 && (uint32_t)material < reading->document.materials->count ? material : FX_IMPORT_NONE;
    }
    if (far_bone) import_note(context, "the mesh %s names a bone past the %u a skin may have", out->name, (uint32_t)UINT16_MAX + 1);
    if (flat_morphs) import_note(context, "the mesh %s has a part with morphs but no normals: its morphs are left out", out->name);
    if (morph_tangents) import_note(context, "the mesh %s's morph targets move its tangents, which are left out", out->name);

    out->vertex_count = mesh.vertex_count;
    out->index_count = mesh.index_count;
    out->positions = mesh.positions;
    out->normals = mesh.normals;
    out->tangents = mesh.tangents;
    out->uv0 = mesh.uv0;
    out->uv1 = mesh.uv1;
    out->colors = mesh.colors;
    out->joints = mesh.joints;
    out->weights = mesh.weights;
    out->indices = mesh.indices;
    if (surfaces.count == 0) {
        fx_import_surface *surface = LIST_PUSH(context->scratch, &surfaces, fx_import_surface);
        surface->material = FX_IMPORT_NONE;
    }
    out->surface_count = surfaces.count;
    fx_import_surface *kept = KEEP_ARRAY(context, fx_import_surface, surfaces.count);
    memcpy(kept, surfaces.items, sizeof(fx_import_surface) * surfaces.count);
    out->surfaces = kept;

    uint32_t kept_morphs = flat_morphs ? 0 : morph_count;
    if (kept_morphs > 0) {
        const json_value *names = json_get(json_get(given, "extras"), "targetNames");
        if (!json_is(names)) names = json_get(json_get(json_at(primitives, 0), "extras"), "targetNames");
        const json_value *weights = json_get(given, "weights");
        fx_import_morph *morphs = KEEP_ZARRAY(context, fx_import_morph, kept_morphs);
        for (uint32_t target = 0; target < kept_morphs; target++) {
            const char *said = json_string(json_at(names, target), NULL);
            morphs[target].name = said != NULL ? arena_text(context->keep, said, strlen(said)) : arena_format(context->keep, "Morph %u", target);
            morphs[target].weight = json_float(json_at(weights, target), 0);
            morphs[target].delta_count = moves[target].deltas.count;
            fx_import_morph_delta *deltas = KEEP_ARRAY(context, fx_import_morph_delta, moves[target].deltas.count);
            if (moves[target].deltas.count > 0) memcpy(deltas, moves[target].deltas.items, sizeof(fx_import_morph_delta) * moves[target].deltas.count);
            morphs[target].deltas = deltas;
        }
        out->morphs = morphs;
        out->morph_count = kept_morphs;
    }
}

/* -------------------------------------------------------------- the rest */

static void read_skins(reader *reading, const json_value *skins, fx_import_skin *out, uint32_t node_count)
{
    import_context *context = reading->context;
    for (uint32_t index = 0; index < skins->count; index++) {
        const json_value *given = json_at(skins, index);
        const json_value *joints = json_get(given, "joints");
        fx_import_skin *skin = &out[index];
        const char *name = json_string(json_get(given, "name"), "");
        skin->name = name[0] != 0 ? arena_text(context->keep, name, strlen(name)) : arena_format(context->keep, "Skin %u", index);
        skin->joint_count = joints->count;
        uint32_t *nodes = KEEP_ARRAY(context, uint32_t, joints->count + 1);
        for (uint32_t joint = 0; joint < joints->count; joint++)
            if (!json_uint(json_at(joints, joint), &nodes[joint]) || nodes[joint] >= node_count) bad(reading);
        skin->joints = nodes;
        float *binds = KEEP_ARRAY(context, float, (size_t)joints->count * 16 + 1);
        mat4 identity = mat4_identity();
        for (uint32_t joint = 0; joint < joints->count; joint++) memcpy(binds + joint * 16, identity.m, sizeof identity.m);
        int32_t accessor = json_index(json_get(given, "inverseBindMatrices"));
        if (accessor >= 0) {
            view matrices = view_of(reading, accessor);
            if (matrices.components != 16 || matrices.count < joints->count) bad(reading);
            for (uint32_t joint = 0; joint < joints->count; joint++)
                for (uint32_t element = 0; element < 16; element++) binds[joint * 16 + element] = view_float(&matrices, joint, element);
        }
        skin->inverse_binds = binds;
    }
}

static void read_animations(reader *reading, const json_value *animations, const json_value *nodes, fx_import_scene *scene)
{
    import_context *context = reading->context;
    fx_import_animation *out = KEEP_ZARRAY(context, fx_import_animation, animations->count + 1);
    bool weights_noted = false;
    for (uint32_t index = 0; index < animations->count; index++) {
        const json_value *given = json_at(animations, index);
        const json_value *channels = json_get(given, "channels");
        const json_value *samplers = json_get(given, "samplers");
        list made = { 0 };
        float length = 0;
        for (uint32_t at = 0; at < channels->count; at++) {
            const json_value *channel = json_at(channels, at);
            const json_value *target = json_get(channel, "target");
            int32_t node = json_index(json_get(target, "node"));
            uint32_t sampler_index = 0;
            if (node < 0) continue;
            if ((uint32_t)node >= nodes->count || !json_uint(json_get(channel, "sampler"), &sampler_index) || sampler_index >= samplers->count) bad(reading);
            const char *path_name = json_string(json_get(target, "path"), "");
            uint32_t path;
            if (strcmp(path_name, "translation") == 0) path = FX_IMPORT_PATH_TRANSLATION;
            else if (strcmp(path_name, "rotation") == 0) path = FX_IMPORT_PATH_ROTATION;
            else if (strcmp(path_name, "scale") == 0) path = FX_IMPORT_PATH_SCALE;
            else if (strcmp(path_name, "weights") == 0) path = FX_IMPORT_PATH_WEIGHTS;
            else continue;
            const json_value *sampler = json_at(samplers, sampler_index);
            const char *how = json_string(json_get(sampler, "interpolation"), "LINEAR");
            uint32_t interpolation = strcmp(how, "STEP") == 0 ? FX_IMPORT_STEP : strcmp(how, "CUBICSPLINE") == 0 ? FX_IMPORT_CUBIC : FX_IMPORT_LINEAR;
            view input = view_of(reading, json_index(json_get(sampler, "input")));
            view output = view_of(reading, json_index(json_get(sampler, "output")));
            uint32_t per_key = interpolation == FX_IMPORT_CUBIC ? 3 : 1;
            if (input.components != 1) bad(reading);
            float *times = KEEP_ARRAY(context, float, input.count + 1);
            for (uint32_t key = 0; key < input.count; key++) times[key] = view_float(&input, key, 0);
            if (path == FX_IMPORT_PATH_WEIGHTS) {
                /* Each key's weights one after another: a channel for each morph. */
                int32_t mesh = scene->nodes[node].mesh;
                if (mesh < 0) continue;
                uint32_t count = scene->meshes[mesh].morph_count;
                if (count == 0) {
                    if (!weights_noted) import_note(context, "the weights of the morphs of a mesh with none are animated");
                    weights_noted = true;
                    continue;
                }
                const json_value *given_mesh = json_at(json_get(reading->document.root, "meshes"), (uint32_t)mesh);
                uint32_t all = json_get(json_at(json_get(given_mesh, "primitives"), 0), "targets")->count;
                if (output.components != 1 || output.count < input.count * per_key * all) bad(reading);
                if (input.count > 0) length = maxf(length, times[input.count - 1]);
                for (uint32_t morph = 0; morph < count; morph++) {
                    float *values = KEEP_ARRAY(context, float, (size_t)input.count * per_key + 1);
                    for (uint32_t value = 0; value < input.count * per_key; value++) values[value] = view_float(&output, (size_t)value * all + morph, 0);
                    fx_import_channel *made_channel = LIST_PUSH(context->scratch, &made, fx_import_channel);
                    *made_channel = (fx_import_channel){ (uint32_t)node, path, interpolation, morph, input.count, 1, times, values };
                }
                continue;
            }
            uint32_t width = path == FX_IMPORT_PATH_ROTATION ? 4 : 3;
            if (output.components != width || output.count < input.count * per_key) bad(reading);
            float *values = KEEP_ARRAY(context, float, (size_t)input.count * per_key * width + 1);
            for (uint32_t value = 0; value < input.count * per_key; value++)
                for (uint32_t component = 0; component < width; component++) values[value * width + component] = view_float(&output, value, component);
            if (input.count > 0) length = maxf(length, times[input.count - 1]);
            fx_import_channel *made_channel = LIST_PUSH(context->scratch, &made, fx_import_channel);
            *made_channel = (fx_import_channel){ (uint32_t)node, path, interpolation, 0, input.count, width, times, values };
        }
        const char *name = json_string(json_get(given, "name"), "");
        out[index].name = name[0] != 0 ? arena_text(context->keep, name, strlen(name)) : arena_format(context->keep, "Animation %u", index);
        out[index].duration = length;
        out[index].channel_count = made.count;
        fx_import_channel *kept = KEEP_ARRAY(context, fx_import_channel, made.count + 1);
        if (made.count > 0) memcpy(kept, made.items, sizeof(fx_import_channel) * made.count);
        out[index].channels = kept;
    }
    scene->animations = out;
    scene->animation_count = animations->count;
}

/* `name` with each `/` made `_`: a node's name is one step of a path. */
static const char *path_safe(import_context *context, const char *name)
{
    char *out = arena_text(context->keep, name, strlen(name));
    if (out == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    for (char *at = out; *at != 0; at++)
        if (*at == '/') *at = '_';
    return out;
}

static void read_nodes(reader *reading, const json_value *nodes, fx_import_scene *scene, uint32_t light_count)
{
    import_context *context = reading->context;
    fx_import_node *out = KEEP_ZARRAY(context, fx_import_node, nodes->count + 1);
    for (uint32_t index = 0; index < nodes->count; index++) out[index].parent = FX_IMPORT_NONE;
    for (uint32_t index = 0; index < nodes->count; index++) {
        const json_value *given = json_at(nodes, index);
        fx_import_node *node = &out[index];
        const char *name = json_string(json_get(given, "name"), "");
        node->name = name[0] != 0 ? path_safe(context, name) : arena_format(context->keep, "Node %u", index);
        const json_value *children = json_get(given, "children");
        uint32_t *kept = KEEP_ARRAY(context, uint32_t, children->count + 1);
        for (uint32_t child = 0; child < children->count; child++) {
            if (!json_uint(json_at(children, child), &kept[child]) || kept[child] >= nodes->count) bad(reading);
            if (out[kept[child]].parent == FX_IMPORT_NONE) out[kept[child]].parent = (int32_t)index;
        }
        node->children = kept;
        node->child_count = children->count;
        node->mesh = json_index(json_get(given, "mesh"));
        if (node->mesh >= (int32_t)scene->mesh_count) bad(reading);
        node->camera = json_index(json_get(given, "camera"));
        if (node->camera >= (int32_t)scene->camera_count) bad(reading);
        node->skin = json_index(json_get(given, "skin"));
        if (node->skin >= (int32_t)scene->skin_count) node->skin = FX_IMPORT_NONE;
        node->light = FX_IMPORT_NONE;
        const json_value *light = json_get(json_get(json_get(given, "extensions"), "KHR_lights_punctual"), "light");
        if (json_is(light)) {
            node->light = json_index(light);
            if (node->light < 0 || (uint32_t)node->light >= light_count) bad(reading);
        }
        node->rotation[3] = 1;
        node->scale[0] = node->scale[1] = node->scale[2] = 1;
        const json_value *matrix = json_get(given, "matrix");
        if (matrix->count == 16) {
            mat4 local = mat4_identity();
            json_floats(matrix, local.m, 16);
            vec3 translation, scale;
            quat rotation;
            mat4_decompose(local, &translation, &rotation, &scale);
            v3_store(translation, node->translation);
            node->rotation[0] = rotation.x, node->rotation[1] = rotation.y, node->rotation[2] = rotation.z, node->rotation[3] = rotation.w;
            v3_store(scale, node->scale);
        } else {
            json_floats(json_get(given, "translation"), node->translation, 3);
            json_floats(json_get(given, "rotation"), node->rotation, 4);
            json_floats(json_get(given, "scale"), node->scale, 3);
            quat turn = quat_norm((quat){ node->rotation[0], node->rotation[1], node->rotation[2], node->rotation[3] });
            node->rotation[0] = turn.x, node->rotation[1] = turn.y, node->rotation[2] = turn.z, node->rotation[3] = turn.w;
        }
        const json_value *weights = json_get(given, "weights");
        if (weights->count > 0) {
            float *kept_weights = KEEP_ZARRAY(context, float, weights->count);
            json_floats(weights, kept_weights, weights->count);
            node->weights = kept_weights;
            node->weight_count = weights->count;
        }
        node->extras = gltf_extras(context, given);
    }
    scene->nodes = out;
    scene->node_count = nodes->count;
}

/* The scene shown: the one it names, the first, or every node no other has as a child. */
static void read_roots(reader *reading, const json_value *root, fx_import_scene *scene)
{
    import_context *context = reading->context;
    const json_value *scenes = json_get(root, "scenes");
    if (scenes->count > 0) {
        uint32_t shown = 0;
        json_uint(json_get(root, "scene"), &shown);
        if (shown >= scenes->count) bad(reading);
        const json_value *nodes = json_get(json_at(scenes, shown), "nodes");
        uint32_t *roots = KEEP_ARRAY(context, uint32_t, nodes->count + 1);
        for (uint32_t at = 0; at < nodes->count; at++)
            if (!json_uint(json_at(nodes, at), &roots[at]) || roots[at] >= scene->node_count) bad(reading);
        scene->roots = roots;
        scene->root_count = nodes->count;
        return;
    }
    uint32_t *roots = KEEP_ARRAY(context, uint32_t, scene->node_count + 1);
    uint32_t count = 0;
    for (uint32_t node = 0; node < scene->node_count; node++)
        if (scene->nodes[node].parent == FX_IMPORT_NONE) roots[count++] = node;
    scene->roots = roots;
    scene->root_count = count;
}

void gltf_read(import_context *context, const uint8_t *bytes, size_t size)
{
    import_scene *held = context->scene;
    fx_import_scene *scene = &held->scene;
    reader reading;
    memset(&reading, 0, sizeof reading);
    reading.context = context;

    /* A .glb's two parts: the document, and the binary buffer if it has one. */
    const char *text = (const char *)bytes;
    size_t text_size = size;
    const uint8_t *bin = NULL;
    uint64_t bin_size = 0;
    if (size >= 4 && memcmp(bytes, "glTF", 4) == 0) {
        if (size < GLB_HEADER + GLB_CHUNK_HEADER) bad(&reading);
        if (read_u32(bytes + 4) != 2) import_fail(context, FX_IMPORT_UNSUPPORTED_MODEL);
        size_t total = read_u32(bytes + 8) < size ? read_u32(bytes + 8) : size;
        text = NULL;
        for (size_t at = GLB_HEADER; at + GLB_CHUNK_HEADER <= total;) {
            uint32_t length = read_u32(bytes + at), kind = read_u32(bytes + at + 4);
            at += GLB_CHUNK_HEADER;
            if (at + length > total) bad(&reading);
            if (kind == GLB_JSON && text == NULL) {
                text = (const char *)bytes + at;
                text_size = length;
            }
            if (kind == GLB_BIN && bin == NULL) {
                bin = bytes + at;
                bin_size = length;
            }
            at += length;
        }
        if (text == NULL) bad(&reading);
    }
    const json_value *root = json_parse(context->scratch, text, text_size);
    if (root == NULL || root->kind != JSON_OBJECT) bad(&reading);
    reading.document.root = root;
    reading.document.textures = json_get(root, "textures");
    reading.document.samplers = json_get(root, "samplers");
    reading.document.materials = json_get(root, "materials");
    reading.accessors = json_get(root, "accessors");
    reading.views = json_get(root, "bufferViews");
    const char *version = json_string(json_get(json_get(root, "asset"), "version"), "");
    if (version[0] != '2') import_fail(context, FX_IMPORT_UNSUPPORTED_MODEL);
    const json_value *required = json_get(root, "extensionsRequired");
    for (uint32_t at = 0; at < required->count; at++) {
        const char *needed = json_string(json_at(required, at), "");
        bool known = false;
        for (size_t check = 0; check < sizeof understood / sizeof understood[0] && !known; check++) known = strcmp(needed, understood[check]) == 0;
        if (!known) import_fail(context, FX_IMPORT_UNSUPPORTED_MODEL);
    }

    /* The buffers: the binary part, a data URI, or a file beside it. */
    const json_value *buffers = json_get(root, "buffers");
    reading.buffer_count = buffers->count;
    reading.buffers = SCRATCH_ARRAY(context, const uint8_t *, buffers->count + 1);
    reading.buffer_sizes = SCRATCH_ARRAY(context, uint64_t, buffers->count + 1);
    for (uint32_t at = 0; at < buffers->count; at++) {
        const json_value *given = json_at(buffers, at);
        const char *uri = json_string(json_get(given, "uri"), NULL);
        int64_t wanted = 0;
        json_int(json_get(given, "byteLength"), &wanted);
        if (uri == NULL) {
            if (at != 0 || bin == NULL) bad(&reading);
            reading.buffers[at] = bin;
            reading.buffer_sizes[at] = bin_size;
        } else if (strncmp(uri, "data:", 5) == 0) {
            reading.buffers[at] = data_uri(&reading, context->scratch, uri, &reading.buffer_sizes[at]);
        } else {
            size_t fetched = 0;
            reading.buffers[at] = import_fetch(context, context->scratch, percent_decoded(context, uri), &fetched);
            if (reading.buffers[at] == NULL) bad(&reading);
            reading.buffer_sizes[at] = fetched;
        }
        if (wanted < 0 || reading.buffer_sizes[at] < (uint64_t)wanted) bad(&reading);
    }
    reading.filled = SCRATCH_ARRAY(context, const uint8_t *, reading.accessors->count + 1);
    memset((void *)reading.filled, 0, sizeof(const uint8_t *) * (reading.accessors->count + 1));

    /* The pictures, as stored. */
    const json_value *images = json_get(root, "images");
    fx_import_image *pictures = KEEP_ZARRAY(context, fx_import_image, images->count + 1);
    for (uint32_t at = 0; at < images->count; at++) {
        const json_value *given = json_at(images, at);
        fx_import_image *picture = &pictures[at];
        const char *name = json_string(json_get(given, "name"), "");
        picture->name = name[0] != 0 ? arena_text(context->keep, name, strlen(name)) : arena_format(context->keep, "Image %u", at);
        const char *mime = json_string(json_get(given, "mimeType"), "");
        picture->mime_type = arena_text(context->keep, mime, strlen(mime));
        int32_t buffer_view = json_index(json_get(given, "bufferView"));
        const char *uri = json_string(json_get(given, "uri"), NULL);
        uint64_t length = 0;
        const uint8_t *stored = NULL;
        bool fetched = false;
        if (buffer_view >= 0) {
            stored = view_bytes(&reading, buffer_view, &length);
        } else if (uri != NULL && strncmp(uri, "data:", 5) == 0) {
            stored = data_uri(&reading, context->scratch, uri, &length);
        } else if (uri != NULL) {
            const char *decoded = percent_decoded(context, uri);
            picture->uri = arena_text(context->keep, decoded, strlen(decoded));
            if (held->options.flags & FX_IMPORT_FETCH_IMAGES) {
                size_t fetched_length = 0;
                stored = import_fetch(context, context->keep, decoded, &fetched_length);
                length = fetched_length;
                fetched = stored != NULL;
                if (stored == NULL) import_note(context, "the picture %s did not read", decoded);
            }
        }
        if (stored != NULL) {
            /* Fetched into the scene's memory, or inside the caller's bytes, which it lends: pointed at, not copied. */
            bool lent = fetched || ((held->options.flags & FX_IMPORT_BORROW_BYTES) && stored >= bytes && stored + length <= bytes + size);
            uint8_t *kept = lent ? NULL : KEEP_ARRAY(context, uint8_t, length + 1);
            if (kept != NULL) memcpy(kept, stored, (size_t)length);
            picture->encoded = lent ? stored : kept;
            picture->encoded_size = (uint32_t)length;
        }
    }
    scene->images = pictures;
    scene->image_count = images->count;

    const json_value *materials = reading.document.materials;
    fx_import_material *made_materials = KEEP_ZARRAY(context, fx_import_material, materials->count + 1);
    for (uint32_t at = 0; at < materials->count; at++) read_material(&reading, json_at(materials, at), at, &made_materials[at]);
    scene->materials = made_materials;
    scene->material_count = materials->count;

    const json_value *meshes = json_get(root, "meshes");
    fx_import_mesh *made_meshes = KEEP_ZARRAY(context, fx_import_mesh, meshes->count + 1);
    for (uint32_t at = 0; at < meshes->count; at++) read_mesh(&reading, json_at(meshes, at), at, &made_meshes[at]);
    scene->meshes = made_meshes;
    scene->mesh_count = meshes->count;

    const json_value *cameras = json_get(root, "cameras");
    fx_import_camera *made_cameras = KEEP_ZARRAY(context, fx_import_camera, cameras->count + 1);
    for (uint32_t at = 0; at < cameras->count; at++) {
        const json_value *given = json_at(cameras, at);
        fx_import_camera *camera = &made_cameras[at];
        const char *name = json_string(json_get(given, "name"), "");
        camera->name = arena_text(context->keep, name, strlen(name));
        camera->yfov = 60.0f * PI_F / 180.0f;
        camera->znear = 0.05f;
        if (json_text_is(json_get(given, "type"), "orthographic")) {
            const json_value *ortho = json_get(given, "orthographic");
            camera->orthographic = 1;
            camera->ymag = json_float(json_get(ortho, "ymag"), 1);
            camera->aspect = json_float(json_get(ortho, "xmag"), 1) / maxf(camera->ymag, 1e-6f);
            camera->znear = json_float(json_get(ortho, "znear"), 0.05f);
            camera->zfar = json_float(json_get(ortho, "zfar"), 4000);
        } else {
            const json_value *persp = json_get(given, "perspective");
            camera->yfov = json_float(json_get(persp, "yfov"), 1);
            camera->aspect = json_float(json_get(persp, "aspectRatio"), 0);
            camera->znear = json_float(json_get(persp, "znear"), 0.05f);
            camera->zfar = json_float(json_get(persp, "zfar"), 0);
        }
    }
    scene->cameras = made_cameras;
    scene->camera_count = cameras->count;

    const json_value *lights = json_get(json_get(json_get(root, "extensions"), "KHR_lights_punctual"), "lights");
    fx_import_light *made_lights = KEEP_ZARRAY(context, fx_import_light, lights->count + 1);
    for (uint32_t at = 0; at < lights->count; at++) {
        const json_value *given = json_at(lights, at);
        fx_import_light *light = &made_lights[at];
        const char *name = json_string(json_get(given, "name"), "");
        light->name = arena_text(context->keep, name, strlen(name));
        const char *kind = json_string(json_get(given, "type"), "point");
        light->kind = strcmp(kind, "directional") == 0 ? FX_IMPORT_LIGHT_DIRECTIONAL : strcmp(kind, "spot") == 0 ? FX_IMPORT_LIGHT_SPOT : FX_IMPORT_LIGHT_POINT;
        light->color[0] = light->color[1] = light->color[2] = 1;
        json_floats(json_get(given, "color"), light->color, 3);
        light->intensity = json_float(json_get(given, "intensity"), 1);
        light->range = json_float(json_get(given, "range"), 0);
        light->outer_cone = PI_F / 4.0f;
        const json_value *spot = json_get(given, "spot");
        light->inner_cone = json_float(json_get(spot, "innerConeAngle"), 0);
        light->outer_cone = json_float(json_get(spot, "outerConeAngle"), PI_F / 4.0f);
    }
    scene->lights = made_lights;
    scene->light_count = lights->count;

    const json_value *skins = json_get(root, "skins");
    const json_value *nodes = json_get(root, "nodes");
    fx_import_skin *made_skins = KEEP_ZARRAY(context, fx_import_skin, skins->count + 1);
    read_skins(&reading, skins, made_skins, nodes->count);
    scene->skins = made_skins;
    scene->skin_count = skins->count;
    read_nodes(&reading, nodes, scene, lights->count);
    read_animations(&reading, json_get(root, "animations"), nodes, scene);
    read_roots(&reading, root, scene);
    scene->extras = gltf_extras(context, root);
    vrm_read(context, &reading.document);
    if (held->options.scale != 1.0f) scene_rescale(context, held->options.scale);
}
