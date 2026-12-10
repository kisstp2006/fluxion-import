/* SPDX-License-Identifier: BSD-2-Clause */
/* The C API from C. The models are written by the test itself - glTF, GLB,
 * a VRM avatar, a VRM animation, one FBX in both its encodings - and read
 * back; Blender's FBX test set, in the folder the first argument names, is
 * set beside Blender's glTF of it; an avatar from outside is read where
 * FLUXION_TEST_VRM names one. */

#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fluxion_image.h"
#include "fluxion_import.h"
#include "fluxion_test.h"
#include "import_compare.h"

enum {
    GLB_MAGIC = 0x46546C67,
    GLB_VERSION = 2,
    GLB_JSON = 0x4E4F534A,
    GLB_BIN = 0x004E4942,
    COMPONENT_UNSIGNED_BYTE = 5121,
    COMPONENT_UNSIGNED_SHORT = 5123,
    COMPONENT_UNSIGNED_INT = 5125,
    COMPONENT_FLOAT = 5126,
    PICTURE_SIDE = 8,
    GRID_SIDE = 48,
    SPHERE_RINGS = 8,
    SPHERE_SEGMENTS = 12,
    BLOCK_TEST_SIDE = 16,
    FBX_VERSION = 7400,
    FBX_MAX_DEPTH = 16,
};

static const float PI = 3.14159265f;

/* ------------------------------------------------------------ bytes */

typedef struct bytes {
    uint8_t *data;
    size_t length;
    size_t capacity;
} bytes;

static void put(bytes *out, const void *from, size_t length)
{
    if (out->length + length + 1 > out->capacity) {
        size_t capacity = out->capacity != 0 ? out->capacity : 256;
        while (out->length + length + 1 > capacity) capacity *= 2;
        out->data = realloc(out->data, capacity);
        FX_REQUIRE(out->data != NULL);
        out->capacity = capacity;
    }
    if (length > 0) memcpy(out->data + out->length, from, length);
    out->length += length;
    /* Text stays terminated. */
    out->data[out->length] = 0;
}

static void say(bytes *out, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(NULL, 0, format, arguments);
    va_end(arguments);
    char *text = malloc((size_t)length + 1);
    FX_REQUIRE(text != NULL);
    va_start(arguments, format);
    vsnprintf(text, (size_t)length + 1, format, arguments);
    va_end(arguments);
    put(out, text, (size_t)length);
    free(text);
}

static void pad(bytes *out, uint8_t with)
{
    while (out->length % 4 != 0) put(out, &with, 1);
}

static const char *text_of(const bytes *held) { return held->data != NULL ? (const char *)held->data : ""; }

static void forget(bytes *held)
{
    free(held->data);
    memset(held, 0, sizeof *held);
}

static void base64(bytes *out, const void *from, size_t length)
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const uint8_t *in = from;
    for (size_t at = 0; at < length; at += 3) {
        uint32_t group = (uint32_t)in[at] << 16 | (at + 1 < length ? (uint32_t)in[at + 1] << 8 : 0) | (at + 2 < length ? in[at + 2] : 0);
        char four[4] = { digits[group >> 18 & 63], digits[group >> 12 & 63], at + 1 < length ? digits[group >> 6 & 63] : '=', at + 2 < length ? digits[group & 63] : '=' };
        put(out, four, 4);
    }
}

static bool read_file(const char *path, bytes *out)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    memset(out, 0, sizeof *out);
    uint8_t *data = malloc((size_t)length + 1);
    bool read = data != NULL && fread(data, 1, (size_t)length, file) == (size_t)length;
    fclose(file);
    if (!read) {
        free(data);
        return false;
    }
    out->data = data;
    out->length = (size_t)length;
    out->capacity = (size_t)length + 1;
    return true;
}

/* ------------------------------------------------------------ a GLB */

/* A glTF's buffer, views and accessors as they are added: what the rest of
 * a test's document points into. */
typedef struct gltf_writer {
    bytes bin;
    bytes views;
    bytes accessors;
    uint32_t view_count;
    uint32_t accessor_count;
} gltf_writer;

static uint32_t add_view(gltf_writer *writer, const void *from, size_t length)
{
    pad(&writer->bin, 0);
    say(&writer->views, "%s{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu}", writer->view_count > 0 ? "," : "", writer->bin.length, length);
    put(&writer->bin, from, length);
    return writer->view_count++;
}

static uint32_t component_size(uint32_t component)
{
    return component == COMPONENT_FLOAT || component == COMPONENT_UNSIGNED_INT ? 4 : component == COMPONENT_UNSIGNED_SHORT ? 2 : 1;
}

static uint32_t type_width(const char *type)
{
    if (strcmp(type, "SCALAR") == 0) return 1;
    if (strcmp(type, "VEC2") == 0) return 2;
    if (strcmp(type, "VEC3") == 0) return 3;
    if (strcmp(type, "VEC4") == 0) return 4;
    return 16;
}

/* `count` items over bytes of their own; three floats with their box, as glTF asks of positions. */
static uint32_t add_accessor(gltf_writer *writer, const void *from, uint32_t component, uint32_t count, const char *type)
{
    uint32_t width = type_width(type);
    uint32_t view = add_view(writer, from, (size_t)component_size(component) * width * count);
    say(&writer->accessors, "%s{\"bufferView\":%u,\"componentType\":%u,\"count\":%u,\"type\":\"%s\"", writer->accessor_count > 0 ? "," : "", view, component,
        count, type);
    if (component == COMPONENT_FLOAT && width == 3) {
        const float *values = from;
        float low[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, high[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
        for (uint32_t item = 0; item < count; item++)
            for (uint32_t axis = 0; axis < 3; axis++) {
                low[axis] = fminf(low[axis], values[item * 3 + axis]);
                high[axis] = fmaxf(high[axis], values[item * 3 + axis]);
            }
        say(&writer->accessors, ",\"min\":[%.9g,%.9g,%.9g],\"max\":[%.9g,%.9g,%.9g]", low[0], low[1], low[2], high[0], high[1], high[2]);
    }
    say(&writer->accessors, "}");
    return writer->accessor_count++;
}

/* The GLB of a document: its asset, buffer, views and accessors, and `rest`. */
static bytes finish_glb(gltf_writer *writer, const char *rest)
{
    bytes json = { 0 };
    say(&json, "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"byteLength\":%zu}],\"bufferViews\":[%s],\"accessors\":[%s]%s%s}", writer->bin.length,
        text_of(&writer->views), text_of(&writer->accessors), rest[0] != 0 ? "," : "", rest);
    pad(&json, ' ');
    pad(&writer->bin, 0);
    bytes out = { 0 };
    uint32_t header[3] = { GLB_MAGIC, GLB_VERSION, (uint32_t)(12 + 8 + json.length + 8 + writer->bin.length) };
    put(&out, header, sizeof header);
    uint32_t json_chunk[2] = { (uint32_t)json.length, GLB_JSON };
    put(&out, json_chunk, sizeof json_chunk);
    put(&out, json.data, json.length);
    uint32_t bin_chunk[2] = { (uint32_t)writer->bin.length, GLB_BIN };
    put(&out, bin_chunk, sizeof bin_chunk);
    put(&out, writer->bin.data, writer->bin.length);
    forget(&json);
    forget(&writer->bin);
    forget(&writer->views);
    forget(&writer->accessors);
    return out;
}

static fx_import_scene *read_model(const bytes *file, uint32_t flags)
{
    fx_import_options options = fx_import_default_options();
    options.flags = flags;
    fx_import_scene *scene = NULL;
    fx_import_status status = fx_import_read(file->data, file->length, &options, &scene);
    if (status != FX_IMPORT_OK) fprintf(stderr, "reading gave status %d\n", (int)status);
    FX_REQUIRE(status == FX_IMPORT_OK && scene != NULL);
    return scene;
}

static bool near(float first, float second, float tolerance) { return fabsf(first - second) <= tolerance; }

/* A picture with something in it: gradients and a hard edge. */
static void make_picture(uint8_t *pixels, uint32_t side)
{
    for (uint32_t y = 0; y < side; y++)
        for (uint32_t x = 0; x < side; x++) {
            uint8_t *pixel = pixels + ((size_t)y * side + x) * 4;
            pixel[0] = (uint8_t)(x * 255 / (side - 1));
            pixel[1] = (uint8_t)(y * 255 / (side - 1));
            pixel[2] = x > side / 2 ? 200 : 40;
            pixel[3] = 255;
        }
}

static bytes png_of(const uint8_t *pixels, uint32_t side)
{
    fx_image_source source;
    memset(&source, 0, sizeof source);
    source.width = side;
    source.height = side;
    source.pixels = pixels;
    source.pixels_size = (uint64_t)side * side * 4;
    source.row_pitch = (uint64_t)side * 4;
    source.format = FX_IMAGE_RGBA8;
    source.origin = FX_IMAGE_TOP_LEFT;
    fx_image_png_options options = { 1, 0 };
    uint64_t scratch_size = 0;
    FX_REQUIRE(fx_image_png_encode_scratch(&source, &options, &scratch_size) == FX_IMAGE_OK);
    void *scratch = malloc((size_t)scratch_size + 1);
    uint64_t bound = fx_image_png_encode_bound(&source, &options);
    fx_image_buffer buffer = { malloc((size_t)bound), (size_t)bound, 0 };
    fx_image_writer writer = { fx_image_buffer_write, &buffer };
    FX_REQUIRE(fx_image_png_encode(&source, &options, scratch, &writer) == FX_IMAGE_OK);
    bytes out = { 0 };
    put(&out, buffer.data, buffer.length);
    free(buffer.data);
    free(scratch);
    return out;
}

/* ------------------------------------------------ what a file is, refusals */

static void detect_and_refuse(void)
{
    FX_CHECK(fx_import_abi_version() == FX_IMPORT_ABI_VERSION);
    gltf_writer writer = { 0 };
    bytes glb = finish_glb(&writer, "\"scenes\":[{\"nodes\":[]}],\"scene\":0");
    FX_CHECK(fx_import_detect(glb.data, glb.length) == FX_IMPORT_SOURCE_GLB);
    const char *gltf = "{\"asset\":{\"version\":\"2.0\"}}";
    FX_CHECK(fx_import_detect((const uint8_t *)gltf, strlen(gltf)) == FX_IMPORT_SOURCE_GLTF);
    const char *ascii = "; FBX 7.4.0 project file\n";
    FX_CHECK(fx_import_detect((const uint8_t *)ascii, strlen(ascii)) == FX_IMPORT_SOURCE_FBX_ASCII);
    const uint8_t binary[] = "Kaydara FBX Binary  \0\x1a\0\xe8\x1c\0\0";
    FX_CHECK(fx_import_detect(binary, sizeof binary - 1) == FX_IMPORT_SOURCE_FBX_BINARY);
    FX_CHECK(fx_import_detect((const uint8_t *)"hello", 5) == -1);

    fx_import_scene *scene = NULL;
    FX_CHECK(fx_import_read((const uint8_t *)"hello", 5, NULL, &scene) == FX_IMPORT_UNKNOWN_FORMAT && scene == NULL);
    FX_CHECK(fx_import_read(NULL, 0, NULL, &scene) == FX_IMPORT_INVALID_ARGUMENT);
    FX_CHECK(fx_import_read(glb.data, glb.length, NULL, NULL) == FX_IMPORT_INVALID_ARGUMENT);
    /* A GLB cut short, glTF of another version, an extension it needs and
     * does not have, an FBX from before 7. */
    FX_CHECK(fx_import_read(glb.data, glb.length - 8, NULL, &scene) == FX_IMPORT_BAD_MODEL);
    const char *future = "{\"asset\":{\"version\":\"3.0\"}}";
    FX_CHECK(fx_import_read((const uint8_t *)future, strlen(future), NULL, &scene) == FX_IMPORT_UNSUPPORTED_MODEL);
    const char *draco = "{\"asset\":{\"version\":\"2.0\"},\"extensionsRequired\":[\"KHR_draco_mesh_compression\"]}";
    FX_CHECK(fx_import_read((const uint8_t *)draco, strlen(draco), NULL, &scene) == FX_IMPORT_UNSUPPORTED_MODEL);
    const char *old = "; FBX 6.1.0 project file\nFBXHeaderExtension:  {\n\tFBXVersion: 6100\n}\n";
    FX_CHECK(fx_import_read((const uint8_t *)old, strlen(old), NULL, &scene) == FX_IMPORT_UNSUPPORTED_MODEL);
    const char *broken = "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":7}]}";
    FX_CHECK(fx_import_read((const uint8_t *)broken, strlen(broken), NULL, &scene) == FX_IMPORT_BAD_MODEL);

    scene = read_model(&glb, 0);
    FX_CHECK(scene->abi_version == FX_IMPORT_ABI_VERSION && scene->source == FX_IMPORT_SOURCE_GLB);
    FX_CHECK(scene->node_count == 0 && scene->mesh_count == 0 && scene->avatar == NULL && scene->motion == NULL);
    fx_import_free(scene);
    fx_import_free(NULL);
    forget(&glb);
    FX_CHECK(strcmp(fx_import_human_bone_name(FX_HUMAN_LEFT_UPPER_ARM), "leftUpperArm") == 0);
    FX_CHECK(strcmp(fx_import_human_bone_name(FX_HUMAN_BONE_COUNT), "") == 0);
    FX_CHECK(strcmp(fx_import_preset_name(FX_PRESET_BLINK_LEFT), "blinkLeft") == 0);
}

/* ------------------------------------- a .gltf with its buffer inside it */

static void triangle_gltf(void)
{
    static const float positions[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    bytes text = { 0 };
    say(&text, "{\"asset\":{\"version\":\"2.0\"},\"buffers\":[{\"byteLength\":%zu,\"uri\":\"data:application/octet-stream;base64,", sizeof positions);
    base64(&text, positions, sizeof positions);
    say(&text, "\"}],\"bufferViews\":[{\"buffer\":0,\"byteLength\":%zu}],"
               "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]}],"
               "\"meshes\":[{\"name\":\"Triangle\",\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
               "\"nodes\":[{\"name\":\"One\",\"mesh\":0,\"translation\":[1,2,3]}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}",
        sizeof positions);
    fx_import_scene *scene = read_model(&text, 0);
    FX_CHECK(scene->source == FX_IMPORT_SOURCE_GLTF);
    FX_REQUIRE(scene->node_count == 1 && scene->mesh_count == 1);
    FX_CHECK(scene->root_count == 1 && scene->roots[0] == 0);
    const fx_import_node *node = &scene->nodes[0];
    FX_CHECK(strcmp(node->name, "One") == 0 && node->mesh == 0 && node->parent == FX_IMPORT_NONE && node->skin == FX_IMPORT_NONE);
    FX_CHECK(node->translation[0] == 1 && node->translation[1] == 2 && node->translation[2] == 3);
    FX_CHECK(node->rotation[3] == 1 && node->scale[0] == 1);
    const fx_import_mesh *mesh = &scene->meshes[0];
    FX_CHECK(strcmp(mesh->name, "Triangle") == 0 && mesh->vertex_count == 3 && mesh->index_count == 3);
    FX_CHECK(mesh->surface_count == 1 && mesh->surfaces[0].material == FX_IMPORT_NONE);
    /* What the file has not is made: flat normals, tangents along u, coordinates of nought. */
    FX_REQUIRE(mesh->normals != NULL && mesh->tangents != NULL && mesh->uv0 != NULL);
    for (uint32_t vertex = 0; vertex < 3; vertex++) {
        FX_CHECK(near(mesh->normals[vertex * 3 + 2], 1, 1e-6f));
        FX_CHECK(mesh->tangents[vertex * 4 + 3] == 1 || mesh->tangents[vertex * 4 + 3] == -1);
    }
    FX_CHECK(mesh->joints == NULL && mesh->colors == NULL && mesh->uv1 == NULL);
    FX_CHECK(mesh->bounds_min[0] == 0 && mesh->bounds_max[0] == 1 && mesh->bounds_max[1] == 1 && mesh->bounds_max[2] == 0);
    fx_import_free(scene);
    forget(&text);
}

/* -------------------------- a skinned, morphed, animated GLB with a picture */

static bytes strip_glb(const bytes *png, uint32_t *picture_view)
{
    static const float positions[18] = { 0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 0, 2, 0, 1, 2, 0 };
    static const float normals[18] = { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
    static const float uvs[12] = { 0, 1, 1, 1, 0, 0.5f, 1, 0.5f, 0, 0, 1, 0 };
    static const uint8_t joints[24] = { 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0 };
    static const float weights[24] = { 1, 0, 0, 0, 1, 0, 0, 0, 0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0 };
    static const uint16_t indices[12] = { 0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4 };
    static const float lifted[18] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.5f, 0, 0, 0.5f };
    static const float binds[32] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1 };
    static const float times[3] = { 0, 0.5f, 1 };
    static const float weight_times[2] = { 0, 1 }, weight_values[2] = { 0, 1 };
    float half = sinf(PI / 8), whole = cosf(PI / 8);
    float turns[12] = { 0, 0, 0, 1, 0, 0, half, whole, 0, 0, 0, 1 };
    gltf_writer writer = { 0 };
    add_accessor(&writer, positions, COMPONENT_FLOAT, 6, "VEC3");
    add_accessor(&writer, normals, COMPONENT_FLOAT, 6, "VEC3");
    add_accessor(&writer, uvs, COMPONENT_FLOAT, 6, "VEC2");
    add_accessor(&writer, joints, COMPONENT_UNSIGNED_BYTE, 6, "VEC4");
    add_accessor(&writer, weights, COMPONENT_FLOAT, 6, "VEC4");
    add_accessor(&writer, indices, COMPONENT_UNSIGNED_SHORT, 12, "SCALAR");
    add_accessor(&writer, lifted, COMPONENT_FLOAT, 6, "VEC3");
    add_accessor(&writer, binds, COMPONENT_FLOAT, 2, "MAT4");
    add_accessor(&writer, times, COMPONENT_FLOAT, 3, "SCALAR");
    add_accessor(&writer, turns, COMPONENT_FLOAT, 3, "VEC4");
    add_accessor(&writer, weight_times, COMPONENT_FLOAT, 2, "SCALAR");
    add_accessor(&writer, weight_values, COMPONENT_FLOAT, 2, "SCALAR");
    *picture_view = add_view(&writer, png->data, png->length);
    bytes rest = { 0 };
    say(&rest,
        "\"meshes\":[{\"name\":\"Strip\",\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"JOINTS_0\":3,\"WEIGHTS_0\":4},"
        "\"indices\":5,\"material\":0,\"targets\":[{\"POSITION\":6}]}],\"extras\":{\"targetNames\":[\"Lift\"]}}],"
        "\"materials\":[{\"name\":\"Skin\",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0},\"metallicFactor\":0}}],"
        "\"textures\":[{\"source\":0}],\"images\":[{\"name\":\"Gradient\",\"bufferView\":%u,\"mimeType\":\"image/png\"}],"
        "\"skins\":[{\"name\":\"Bones\",\"joints\":[1,2],\"inverseBindMatrices\":7}],"
        "\"animations\":[{\"name\":\"Wave\",\"samplers\":[{\"input\":8,\"output\":9},{\"input\":10,\"output\":11}],"
        "\"channels\":[{\"sampler\":0,\"target\":{\"node\":2,\"path\":\"rotation\"}},{\"sampler\":1,\"target\":{\"node\":3,\"path\":\"weights\"}}]}],"
        "\"nodes\":[{\"name\":\"Armature\",\"children\":[1,3]},{\"name\":\"Root\",\"children\":[2]},{\"name\":\"Tip\",\"translation\":[0,1,0]},"
        "{\"name\":\"Strip\",\"mesh\":0,\"skin\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0",
        *picture_view);
    bytes glb = finish_glb(&writer, text_of(&rest));
    forget(&rest);
    return glb;
}

static void skinned_glb(void)
{
    uint8_t pixels[PICTURE_SIDE * PICTURE_SIDE * 4];
    make_picture(pixels, PICTURE_SIDE);
    bytes png = png_of(pixels, PICTURE_SIDE);
    uint32_t picture_view = 0;
    bytes glb = strip_glb(&png, &picture_view);
    fx_import_scene *scene = read_model(&glb, 0);
    FX_REQUIRE(scene->node_count == 4 && scene->mesh_count == 1 && scene->skin_count == 1 && scene->animation_count == 1);
    FX_CHECK(scene->nodes[2].parent == 1 && scene->nodes[1].parent == 0 && scene->nodes[3].skin == 0 && scene->nodes[3].mesh == 0);

    const fx_import_mesh *mesh = &scene->meshes[0];
    FX_CHECK(mesh->vertex_count == 6 && mesh->index_count == 12);
    FX_REQUIRE(mesh->joints != NULL && mesh->weights != NULL);
    uint32_t top = 0;
    for (uint32_t vertex = 0; vertex < mesh->vertex_count; vertex++)
        if (mesh->positions[vertex * 3 + 1] == 2) top = vertex;
    /* As the file has them: the tip's bone second, all of the weight on it. */
    FX_CHECK(mesh->joints[top * 4 + 1] == 1 && mesh->weights[top * 4 + 1] == 1 && mesh->weights[top * 4] == 0);
    FX_REQUIRE(mesh->morph_count == 1);
    const fx_import_morph *lift = &mesh->morphs[0];
    FX_CHECK(strcmp(lift->name, "Lift") == 0 && lift->delta_count == 2);
    for (uint32_t at = 0; at < lift->delta_count; at++) FX_CHECK(lift->deltas[at].position[2] == 0.5f);

    const fx_import_skin *skin = &scene->skins[0];
    FX_CHECK(skin->joint_count == 2 && skin->joints[0] == 1 && skin->joints[1] == 2);
    FX_CHECK(skin->inverse_binds[16 + 13] == -1);
    FX_CHECK(skin->bone_parents[0] == FX_IMPORT_NONE && skin->bone_parents[1] == 0);
    FX_CHECK(skin->bone_rests[10 + 1] == 1 && skin->bone_rests[10 + 6] == 1);

    const fx_import_animation *wave = &scene->animations[0];
    FX_CHECK(strcmp(wave->name, "Wave") == 0 && wave->duration == 1 && wave->channel_count == 2);
    FX_CHECK(wave->channels[0].node == 2 && wave->channels[0].path == FX_IMPORT_PATH_ROTATION && wave->channels[0].key_count == 3 && wave->channels[0].width == 4);
    FX_CHECK(wave->channels[1].node == 3 && wave->channels[1].path == FX_IMPORT_PATH_WEIGHTS && wave->channels[1].morph == 0);

    FX_REQUIRE(scene->material_count == 1 && scene->image_count == 1);
    FX_CHECK(strcmp(scene->materials[0].name, "Skin") == 0 && scene->materials[0].base_color_texture.image == 0 && scene->materials[0].metallic == 0);
    const fx_import_image *picture = &scene->images[0];
    FX_CHECK(picture->usage == FX_IMPORT_USAGE_COLOR && strcmp(picture->mime_type, "image/png") == 0 && picture->encoded_size == png.length);
    FX_CHECK(picture->encoded != NULL && (picture->encoded < glb.data || picture->encoded >= glb.data + glb.length));

    /* The picture, decoded and compressed with its mips: BC7 in sRGB, 8, 4, 2 and 1 wide. */
    FX_REQUIRE(fx_import_process_image(scene, 0, FX_IMPORT_DECODE_IMAGES | FX_IMPORT_COMPRESS_IMAGES | FX_IMPORT_KEEP_IMAGE_PIXELS, 0) == FX_IMPORT_OK);
    FX_CHECK(picture->format == FX_IMPORT_FORMAT_BC7_SRGB && picture->width == PICTURE_SIDE && picture->height == PICTURE_SIDE);
    FX_CHECK(picture->mip_count == 4 && picture->mip_sizes[0] == 64 && picture->mip_sizes[3] == 16 && picture->data_size == 64 + 16 * 3);
    FX_REQUIRE(picture->pixels != NULL && picture->data != NULL);
    FX_CHECK(memcmp(picture->pixels, pixels, sizeof pixels) == 0);
    uint8_t back[PICTURE_SIDE * PICTURE_SIDE * 4];
    FX_REQUIRE(fx_import_decompress(FX_IMPORT_FORMAT_BC7_SRGB, picture->data, PICTURE_SIDE, PICTURE_SIDE, back) == FX_IMPORT_OK);
    int worst = 0;
    for (size_t at = 0; at < sizeof back; at++) worst = abs((int)back[at] - (int)pixels[at]) > worst ? abs((int)back[at] - (int)pixels[at]) : worst;
    /* One line through colour and alpha a block: a hard edge across a
     * gradient costs some. */
    FX_CHECK(worst <= 64);

    /* One meshlet, flat: its cone faces +z and is as narrow as one. */
    FX_REQUIRE(fx_import_process_mesh(scene, 0, FX_IMPORT_MESHLETS) == FX_IMPORT_OK);
    FX_REQUIRE(mesh->meshlet_count == 1);
    FX_CHECK(mesh->meshlets[0].triangle_count == 4 && mesh->meshlets[0].vertex_count == 6 && mesh->lod_level_count == 1);
    FX_CHECK(mesh->meshlets[0].cone_axis[2] > 0.99f && mesh->meshlets[0].cone_cutoff < 0.05f);

    /* Its clips: a bone track for the tip, a morph track for the lift. */
    const char *json = NULL;
    size_t length = 0;
    FX_REQUIRE(fx_import_clips(scene, FX_IMPORT_CLIPS_LOOP, NULL, &json, &length) == FX_IMPORT_OK);
    FX_CHECK(json != NULL && strlen(json) == length);
    FX_CHECK(strstr(json, "\"fluxion_animation\":1") != NULL && strstr(json, "\"name\":\"Wave\"") != NULL);
    FX_CHECK(strstr(json, "\"bone\":\"Tip\"") != NULL && strstr(json, "\"morph\":\"Lift\"") != NULL && strstr(json, "\"loop\":\"repeat\"") != NULL);
    fx_import_free(scene);

    /* Lent bytes are pointed at rather than copied. */
    scene = read_model(&glb, FX_IMPORT_BORROW_BYTES);
    FX_CHECK(scene->images[0].encoded >= glb.data && scene->images[0].encoded + png.length <= glb.data + glb.length);
    fx_import_free(scene);
    forget(&glb);
    forget(&png);
}

/* ------------------------------------------------- meshlets and their levels */

static void grid_lod(void)
{
    enum { CORNERS = GRID_SIDE + 1, TRIANGLES = GRID_SIDE * GRID_SIDE * 2 };
    float *positions = malloc(sizeof(float) * 3 * CORNERS * CORNERS), *normals = malloc(sizeof(float) * 3 * CORNERS * CORNERS);
    uint32_t *indices = malloc(sizeof(uint32_t) * 3 * TRIANGLES);
    FX_REQUIRE(positions != NULL && normals != NULL && indices != NULL);
    /* A gentle swell, its normals smooth: without them glTF asks for flat
     * ones, and no two triangles would share a corner. */
    for (uint32_t row = 0; row < CORNERS; row++)
        for (uint32_t column = 0; column < CORNERS; column++) {
            size_t at = ((size_t)row * CORNERS + column) * 3;
            float x = (float)column / GRID_SIDE, y = (float)row / GRID_SIDE;
            positions[at] = x, positions[at + 1] = y, positions[at + 2] = 0.05f * sinf(x * 6) * cosf(y * 6);
            float slope_x = 0.3f * cosf(x * 6) * cosf(y * 6), slope_y = -0.3f * sinf(x * 6) * sinf(y * 6);
            float length = sqrtf(slope_x * slope_x + slope_y * slope_y + 1);
            normals[at] = -slope_x / length, normals[at + 1] = -slope_y / length, normals[at + 2] = 1 / length;
        }
    uint32_t written = 0;
    for (uint32_t row = 0; row < GRID_SIDE; row++)
        for (uint32_t column = 0; column < GRID_SIDE; column++) {
            uint32_t corner = row * CORNERS + column;
            uint32_t quad[6] = { corner, corner + 1, corner + CORNERS + 1, corner, corner + CORNERS + 1, corner + CORNERS };
            memcpy(indices + written, quad, sizeof quad);
            written += 6;
        }
    gltf_writer writer = { 0 };
    add_accessor(&writer, positions, COMPONENT_FLOAT, CORNERS * CORNERS, "VEC3");
    add_accessor(&writer, normals, COMPONENT_FLOAT, CORNERS * CORNERS, "VEC3");
    add_accessor(&writer, indices, COMPONENT_UNSIGNED_INT, TRIANGLES * 3, "SCALAR");
    bytes glb = finish_glb(&writer, "\"meshes\":[{\"name\":\"Grid\",\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":2}]}],"
                                    "\"nodes\":[{\"name\":\"Grid\",\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0");
    fx_import_scene *scene = read_model(&glb, FX_IMPORT_CLUSTER_LOD);
    const fx_import_mesh *mesh = &scene->meshes[0];
    FX_CHECK(mesh->lod_level_count >= 3);
    uint32_t level_zero = 0, broken_corners = 0, unordered = 0, coarsest = 0;
    for (uint32_t index = 0; index < mesh->meshlet_count; index++) {
        const fx_import_meshlet *meshlet = &mesh->meshlets[index];
        FX_CHECK(meshlet->vertex_count <= FX_IMPORT_MESHLET_VERTICES && meshlet->triangle_count <= FX_IMPORT_MESHLET_TRIANGLES && meshlet->triangle_count > 0);
        FX_CHECK(meshlet->vertex_offset + meshlet->vertex_count <= mesh->meshlet_vertex_count);
        for (uint32_t corner = 0; corner < meshlet->triangle_count * 3; corner++)
            broken_corners += mesh->meshlet_triangles[meshlet->triangle_offset + corner] >= meshlet->vertex_count;
        if (meshlet->level == 0) level_zero += meshlet->triangle_count;
        /* The error grows from a meshlet to what replaces it. */
        unordered += !(meshlet->parent_error > meshlet->lod_error);
        coarsest += meshlet->parent_error == FLT_MAX;
        FX_REQUIRE(meshlet->group < mesh->meshlet_group_count);
        const fx_import_meshlet_group *group = &mesh->meshlet_groups[meshlet->group];
        FX_CHECK(index >= group->first_meshlet && index < group->first_meshlet + group->meshlet_count);
    }
    FX_CHECK(broken_corners == 0 && unordered == 0 && coarsest > 0);
    FX_CHECK(level_zero == TRIANGLES);
    fx_import_free(scene);
    forget(&glb);
    free(positions);
    free(normals);
    free(indices);
}

/* -------------------------------------------- a VRM 1.0 avatar with a face */

static void vrm_avatar(void)
{
    enum { COLUMNS = SPHERE_SEGMENTS + 1, ROWS = SPHERE_RINGS + 1, VERTICES = COLUMNS * ROWS, TRIANGLES = SPHERE_RINGS * SPHERE_SEGMENTS * 2 };
    static const float center[3] = { 0, 1.5f, 0 };
    static const float radius = 0.1f;
    float positions[VERTICES * 3], normals[VERTICES * 3], weights[VERTICES * 4];
    uint8_t joints[VERTICES * 4];
    uint16_t indices[TRIANGLES * 3];
    for (uint32_t ring = 0; ring < ROWS; ring++)
        for (uint32_t segment = 0; segment < COLUMNS; segment++) {
            uint32_t vertex = ring * COLUMNS + segment;
            float polar = PI * (float)ring / SPHERE_RINGS, azimuth = 2 * PI * (float)segment / SPHERE_SEGMENTS;
            float out[3] = { sinf(polar) * cosf(azimuth), cosf(polar), sinf(polar) * sinf(azimuth) };
            for (uint32_t axis = 0; axis < 3; axis++) {
                normals[vertex * 3 + axis] = out[axis];
                positions[vertex * 3 + axis] = center[axis] + radius * out[axis];
            }
            joints[vertex * 4] = 2, joints[vertex * 4 + 1] = joints[vertex * 4 + 2] = joints[vertex * 4 + 3] = 0;
            weights[vertex * 4] = 1, weights[vertex * 4 + 1] = weights[vertex * 4 + 2] = weights[vertex * 4 + 3] = 0;
        }
    uint32_t written = 0;
    for (uint32_t ring = 0; ring < SPHERE_RINGS; ring++)
        for (uint32_t segment = 0; segment < SPHERE_SEGMENTS; segment++) {
            uint16_t here = (uint16_t)(ring * COLUMNS + segment), below = (uint16_t)(here + COLUMNS);
            uint16_t two[6] = { here, (uint16_t)(here + 1), below, (uint16_t)(here + 1), (uint16_t)(below + 1), below };
            memcpy(indices + written, two, sizeof two);
            written += 6;
        }
    static const float binds[48] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1.2f, 0, 1,
                                     1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1.4f, 0, 1 };
    gltf_writer writer = { 0 };
    add_accessor(&writer, positions, COMPONENT_FLOAT, VERTICES, "VEC3");
    add_accessor(&writer, normals, COMPONENT_FLOAT, VERTICES, "VEC3");
    add_accessor(&writer, joints, COMPONENT_UNSIGNED_BYTE, VERTICES, "VEC4");
    add_accessor(&writer, weights, COMPONENT_FLOAT, VERTICES, "VEC4");
    add_accessor(&writer, indices, COMPONENT_UNSIGNED_SHORT, TRIANGLES * 3, "SCALAR");
    add_accessor(&writer, binds, COMPONENT_FLOAT, 3, "MAT4");
    bytes glb = finish_glb(
        &writer,
        "\"extensionsUsed\":[\"VRMC_vrm\"],"
        "\"extensions\":{\"VRMC_vrm\":{\"specVersion\":\"1.0\",\"meta\":{\"name\":\"Ball\",\"version\":\"1\",\"authors\":[\"Fluxion\"],"
        "\"licenseUrl\":\"https://vrm.dev/licenses/1.0/\"},\"humanoid\":{\"humanBones\":{\"hips\":{\"node\":0},\"spine\":{\"node\":1},\"head\":{\"node\":2}}},"
        "\"expressions\":{\"preset\":{\"happy\":{\"isBinary\":true}}}}},"
        "\"meshes\":[{\"name\":\"Face\",\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"JOINTS_0\":2,\"WEIGHTS_0\":3},\"indices\":4,\"material\":0}]}],"
        "\"materials\":[{\"name\":\"N00_000_00_Face_00_SKIN (Instance)\"}],\"skins\":[{\"joints\":[0,1,2],\"inverseBindMatrices\":5}],"
        "\"nodes\":[{\"name\":\"Hips\",\"translation\":[0,1,0],\"children\":[1]},{\"name\":\"Spine\",\"translation\":[0,0.2,0],\"children\":[2]},"
        "{\"name\":\"Head\",\"translation\":[0,0.2,0]},{\"name\":\"Face\",\"mesh\":0,\"skin\":0}],\"scenes\":[{\"nodes\":[0,3]}],\"scene\":0");
    fx_import_scene *scene = read_model(&glb, FX_IMPORT_TOON);
    const fx_import_avatar *avatar = scene->avatar;
    FX_REQUIRE(avatar != NULL && scene->motion == NULL);
    FX_CHECK(avatar->version == 1 && strcmp(avatar->spec_version, "1.0") == 0 && avatar->front[2] == 1);
    FX_CHECK(strcmp(avatar->meta.name, "Ball") == 0 && avatar->meta.author_count == 1 && strcmp(avatar->meta.authors[0], "Fluxion") == 0);
    FX_CHECK(avatar->human_bones[FX_HUMAN_HIPS] == 0 && avatar->human_bones[FX_HUMAN_SPINE] == 1 && avatar->human_bones[FX_HUMAN_HEAD] == 2);
    FX_CHECK(avatar->human_bones[FX_HUMAN_LEFT_HAND] == FX_IMPORT_NONE);
    /* The bones VRM asks for and it has not are said. */
    FX_CHECK(scene->note_count > 0);
    bool happy = false;
    for (uint32_t at = 0; at < avatar->expression_count; at++)
        happy |= avatar->expressions[at].preset == FX_PRESET_HAPPY && strcmp(avatar->expressions[at].name, "happy") == 0 && avatar->expressions[at].binary;
    FX_CHECK(happy);

    /* The face is found, and the head fitted round it: a ball 0.1 across
     * its middle, 0.1 above the head bone. */
    const fx_import_mesh *mesh = &scene->meshes[0];
    FX_CHECK(mesh->surfaces[0].toon_part == FX_IMPORT_TOON_PART_FACE);
    FX_REQUIRE(mesh->outline_normals != NULL && mesh->face_normals != NULL);
    const fx_import_head *head = &avatar->head;
    FX_REQUIRE(head->found);
    FX_CHECK(near(head->center[0], 0, 0.01f) && near(head->center[1], 0.1f, 0.01f) && near(head->center[2], 0, 0.01f));
    for (uint32_t axis = 0; axis < 3; axis++) FX_CHECK(near(head->radii[axis], radius, 0.01f));
    uint32_t astray = 0;
    for (uint32_t vertex = 0; vertex < mesh->vertex_count; vertex++) {
        const float *place = mesh->positions + vertex * 3, *normal = mesh->face_normals + vertex * 3;
        float out[3] = { place[0] - center[0], place[1] - center[1], place[2] - center[2] };
        float length = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
        astray += (out[0] * normal[0] + out[1] * normal[1] + out[2] * normal[2]) / length < 0.95f;
    }
    FX_CHECK(astray == 0);
    fx_import_free(scene);
    forget(&glb);
}

/* --------------------------------------------- a VRM animation and its clip */

static void vrma_motion(void)
{
    static const float times[2] = { 0, 1 };
    float nod[8] = { 0, 0, 0, 1, sinf(PI / 12), 0, 0, cosf(PI / 12) };
    static const float smile[6] = { 0, 0, 0, 1, 0, 0 };
    static const float rise[6] = { 0, 1, 0, 0, 1.1f, 0 };
    gltf_writer writer = { 0 };
    add_accessor(&writer, times, COMPONENT_FLOAT, 2, "SCALAR");
    add_accessor(&writer, nod, COMPONENT_FLOAT, 2, "VEC4");
    add_accessor(&writer, smile, COMPONENT_FLOAT, 2, "VEC3");
    add_accessor(&writer, rise, COMPONENT_FLOAT, 2, "VEC3");
    bytes glb = finish_glb(
        &writer,
        "\"extensionsUsed\":[\"VRMC_vrm_animation\"],"
        "\"extensions\":{\"VRMC_vrm_animation\":{\"specVersion\":\"1.0\",\"humanoid\":{\"humanBones\":{\"hips\":{\"node\":0},\"spine\":{\"node\":1},"
        "\"head\":{\"node\":2}}},\"expressions\":{\"preset\":{\"happy\":{\"node\":3}}}}},"
        "\"animations\":[{\"name\":\"Nod\",\"samplers\":[{\"input\":0,\"output\":1},{\"input\":0,\"output\":2},{\"input\":0,\"output\":3}],"
        "\"channels\":[{\"sampler\":0,\"target\":{\"node\":2,\"path\":\"rotation\"}},{\"sampler\":1,\"target\":{\"node\":3,\"path\":\"translation\"}},"
        "{\"sampler\":2,\"target\":{\"node\":0,\"path\":\"translation\"}}]}],"
        "\"nodes\":[{\"name\":\"hips\",\"translation\":[0,1,0],\"children\":[1]},{\"name\":\"spine\",\"translation\":[0,0.2,0],\"children\":[2]},"
        "{\"name\":\"head\",\"translation\":[0,0.2,0]},{\"name\":\"happy\"}],\"scenes\":[{\"nodes\":[0,3]}],\"scene\":0");
    fx_import_scene *scene = read_model(&glb, 0);
    const fx_import_motion *motion = scene->motion;
    FX_REQUIRE(motion != NULL && scene->avatar == NULL);
    FX_CHECK(strcmp(motion->spec_version, "1.0") == 0 && motion->human_bones[FX_HUMAN_HEAD] == 2 && motion->human_bones[FX_HUMAN_HIPS] == 0);
    FX_CHECK(motion->expression_count == 1 && strcmp(motion->expressions[0].name, "happy") == 0 && motion->expressions[0].node == 3);
    const char *json = NULL;
    size_t length = 0;
    FX_REQUIRE(fx_import_clips(scene, 0, NULL, &json, &length) == FX_IMPORT_OK);
    FX_CHECK(strstr(json, "\"name\":\"Nod\"") != NULL && strstr(json, "\"loop\"") == NULL);
    FX_CHECK(strstr(json, "\"humanoid\":\"head\"") != NULL && strstr(json, "\"humanoid\":\"hips\"") != NULL);
    FX_CHECK(strstr(json, "\"expression\":\"happy\"") != NULL && strstr(json, "\"bone\":") == NULL);
    fx_import_free(scene);
    forget(&glb);
}

/* ------------------------------------------- one FBX, binary and ASCII */

/* Writes one tree of FBX nodes twice at once, as a binary file and as an
 * ASCII one, so the two can be read and set beside each other. */
typedef struct fbx_twin {
    bytes binary;
    bytes ascii;
    size_t record[FBX_MAX_DEPTH];      /* each open node's record, to fill in at its end */
    size_t properties_at[FBX_MAX_DEPTH];
    size_t properties_end[FBX_MAX_DEPTH];
    uint32_t property_count[FBX_MAX_DEPTH];
    bool has_children[FBX_MAX_DEPTH];
    uint32_t depth;
} fbx_twin;

static void fbx_indent(fbx_twin *twin, uint32_t depth)
{
    for (uint32_t at = 0; at < depth; at++) put(&twin->ascii, "\t", 1);
}

static void fbx_begin(fbx_twin *twin)
{
    const uint8_t header[27] = "Kaydara FBX Binary  \0\x1a\0";
    put(&twin->binary, header, 23);
    uint32_t version = FBX_VERSION;
    put(&twin->binary, &version, sizeof version);
    say(&twin->ascii, "; FBX 7.4.0 project file\n");
}

static void fbx_open(fbx_twin *twin, const char *name)
{
    FX_REQUIRE(twin->depth < FBX_MAX_DEPTH);
    if (twin->depth > 0) {
        uint32_t parent = twin->depth - 1;
        if (!twin->has_children[parent]) {
            twin->has_children[parent] = true;
            twin->properties_end[parent] = twin->binary.length;
            say(&twin->ascii, " {\n");
        }
    }
    uint32_t depth = twin->depth++;
    twin->record[depth] = twin->binary.length;
    uint32_t blank[3] = { 0, 0, 0 };
    put(&twin->binary, blank, sizeof blank);
    uint8_t length = (uint8_t)strlen(name);
    put(&twin->binary, &length, 1);
    put(&twin->binary, name, length);
    twin->properties_at[depth] = twin->binary.length;
    twin->property_count[depth] = 0;
    twin->has_children[depth] = false;
    fbx_indent(twin, depth);
    say(&twin->ascii, "%s: ", name);
}

/* The binary's kind letter, and the ASCII's separator before a property. */
static void fbx_property(fbx_twin *twin, char kind)
{
    uint32_t depth = twin->depth - 1;
    if (twin->property_count[depth]++ > 0) say(&twin->ascii, ", ");
    put(&twin->binary, &kind, 1);
}

static void fbx_long(fbx_twin *twin, int64_t value)
{
    fbx_property(twin, 'L');
    put(&twin->binary, &value, sizeof value);
    say(&twin->ascii, "%lld", (long long)value);
}

static void fbx_int(fbx_twin *twin, int32_t value)
{
    fbx_property(twin, 'I');
    put(&twin->binary, &value, sizeof value);
    say(&twin->ascii, "%d", value);
}

static void fbx_double(fbx_twin *twin, double value)
{
    fbx_property(twin, 'D');
    put(&twin->binary, &value, sizeof value);
    say(&twin->ascii, "%.17g", value);
}

static void fbx_string(fbx_twin *twin, const char *text)
{
    fbx_property(twin, 'S');
    uint32_t length = (uint32_t)strlen(text);
    put(&twin->binary, &length, sizeof length);
    put(&twin->binary, text, length);
    say(&twin->ascii, "\"%s\"", text);
}

/* An object's name: "Name\0\1Class" in binary, "Class::Name" in ASCII. */
static void fbx_object_name(fbx_twin *twin, const char *name, const char *kind)
{
    fbx_property(twin, 'S');
    uint32_t length = (uint32_t)(strlen(name) + 2 + strlen(kind));
    put(&twin->binary, &length, sizeof length);
    put(&twin->binary, name, strlen(name));
    put(&twin->binary, "\0\1", 2);
    put(&twin->binary, kind, strlen(kind));
    say(&twin->ascii, "\"%s::%s\"", kind, name);
}

static void fbx_array(fbx_twin *twin, char kind, const void *items, uint32_t count)
{
    fbx_property(twin, kind);
    uint32_t size = kind == 'd' ? 8 : 4;
    uint32_t header[3] = { count, 0, count * size };
    put(&twin->binary, header, sizeof header);
    put(&twin->binary, items, (size_t)count * size);
    say(&twin->ascii, "*%u {\n", count);
    fbx_indent(twin, twin->depth);
    say(&twin->ascii, "a: ");
    for (uint32_t at = 0; at < count; at++) {
        if (kind == 'd') say(&twin->ascii, at > 0 ? ",%.17g" : "%.17g", ((const double *)items)[at]);
        else say(&twin->ascii, at > 0 ? ",%d" : "%d", ((const int32_t *)items)[at]);
    }
    say(&twin->ascii, "\n");
    fbx_indent(twin, twin->depth - 1);
    say(&twin->ascii, "}");
}

static void fbx_close(fbx_twin *twin)
{
    uint32_t depth = --twin->depth;
    size_t properties_end = twin->has_children[depth] ? twin->properties_end[depth] : twin->binary.length;
    if (twin->has_children[depth]) {
        uint8_t null_record[13] = { 0 };
        put(&twin->binary, null_record, sizeof null_record);
        fbx_indent(twin, depth);
        say(&twin->ascii, "}\n");
    } else {
        say(&twin->ascii, "\n");
    }
    uint32_t filled[3] = { (uint32_t)twin->binary.length, twin->property_count[depth], (uint32_t)(properties_end - twin->properties_at[depth]) };
    memcpy(twin->binary.data + twin->record[depth], filled, sizeof filled);
}

/* P: "name", "type", "label", "flags", numbers... */
static void fbx_p(fbx_twin *twin, const char *name, const char *type, const double *numbers, uint32_t count, bool whole)
{
    fbx_open(twin, "P");
    fbx_string(twin, name);
    fbx_string(twin, type);
    fbx_string(twin, "");
    fbx_string(twin, whole ? "" : "A");
    for (uint32_t at = 0; at < count; at++) {
        if (whole) fbx_int(twin, (int32_t)numbers[at]);
        else fbx_double(twin, numbers[at]);
    }
    fbx_close(twin);
}

static void fbx_connect(fbx_twin *twin, int64_t child, int64_t parent)
{
    fbx_open(twin, "C");
    fbx_string(twin, "OO");
    fbx_long(twin, child);
    fbx_long(twin, parent);
    fbx_close(twin);
}

/* A box one unit across, its six faces quads, at (1, 2, 3); a red material on it. */
static void fbx_box(fbx_twin *twin)
{
    static const double corners[24] = { -0.5, -0.5, -0.5, 0.5, -0.5, -0.5, 0.5, 0.5, -0.5, -0.5, 0.5, -0.5,
                                        -0.5, -0.5, 0.5,  0.5, -0.5, 0.5,  0.5, 0.5, 0.5,  -0.5, 0.5, 0.5 };
    /* Each face's last corner made negative, less one: how FBX ends a polygon. */
    static const int32_t faces[24] = { 0, 3, 2, -2, 4, 5, 6, -8, 0, 1, 5, -5, 1, 2, 6, -6, 2, 3, 7, -7, 3, 0, 4, -8 };
    static const double y_up[1] = { 1 }, z_front[1] = { 2 }, x_coord[1] = { 0 }, plus[1] = { 1 }, metres[1] = { 100 };
    static const double place[3] = { 1, 2, 3 }, red[3] = { 0.8, 0.1, 0.1 };
    fbx_begin(twin);
    fbx_open(twin, "FBXHeaderExtension");
    fbx_open(twin, "FBXVersion");
    fbx_int(twin, FBX_VERSION);
    fbx_close(twin);
    fbx_close(twin);
    fbx_open(twin, "GlobalSettings");
    fbx_open(twin, "Properties70");
    fbx_p(twin, "UpAxis", "int", y_up, 1, true);
    fbx_p(twin, "UpAxisSign", "int", plus, 1, true);
    fbx_p(twin, "FrontAxis", "int", z_front, 1, true);
    fbx_p(twin, "FrontAxisSign", "int", plus, 1, true);
    fbx_p(twin, "CoordAxis", "int", x_coord, 1, true);
    fbx_p(twin, "CoordAxisSign", "int", plus, 1, true);
    fbx_p(twin, "UnitScaleFactor", "double", metres, 1, false);
    fbx_close(twin);
    fbx_close(twin);
    fbx_open(twin, "Objects");
    fbx_open(twin, "Geometry");
    fbx_long(twin, 1000);
    fbx_object_name(twin, "Box", "Geometry");
    fbx_string(twin, "Mesh");
    fbx_open(twin, "Vertices");
    fbx_array(twin, 'd', corners, 24);
    fbx_close(twin);
    fbx_open(twin, "PolygonVertexIndex");
    fbx_array(twin, 'i', faces, 24);
    fbx_close(twin);
    fbx_close(twin);
    fbx_open(twin, "Model");
    fbx_long(twin, 2000);
    fbx_object_name(twin, "Box", "Model");
    fbx_string(twin, "Mesh");
    fbx_open(twin, "Properties70");
    fbx_p(twin, "Lcl Translation", "Lcl Translation", place, 3, false);
    fbx_close(twin);
    fbx_close(twin);
    fbx_open(twin, "Material");
    fbx_long(twin, 3000);
    fbx_object_name(twin, "Red", "Material");
    fbx_string(twin, "");
    fbx_open(twin, "Properties70");
    fbx_p(twin, "DiffuseColor", "Color", red, 3, false);
    fbx_close(twin);
    fbx_close(twin);
    fbx_close(twin);
    fbx_open(twin, "Connections");
    fbx_connect(twin, 2000, 0);
    fbx_connect(twin, 1000, 2000);
    fbx_connect(twin, 3000, 2000);
    fbx_close(twin);
    uint8_t null_record[13] = { 0 };
    put(&twin->binary, null_record, sizeof null_record);
}

static void fbx_twins(void)
{
    fbx_twin twin;
    memset(&twin, 0, sizeof twin);
    fbx_box(&twin);
    FX_CHECK(fx_import_detect(twin.binary.data, twin.binary.length) == FX_IMPORT_SOURCE_FBX_BINARY);
    FX_CHECK(fx_import_detect(twin.ascii.data, twin.ascii.length) == FX_IMPORT_SOURCE_FBX_ASCII);
    fx_import_scene *binary = read_model(&twin.binary, 0), *ascii = read_model(&twin.ascii, 0);
    const fx_import_scene *both[2] = { binary, ascii };
    for (uint32_t which = 0; which < 2; which++) {
        const fx_import_scene *scene = both[which];
        FX_CHECK(scene->source == (which == 0 ? FX_IMPORT_SOURCE_FBX_BINARY : FX_IMPORT_SOURCE_FBX_ASCII));
        FX_CHECK(near(scene->unit_in_metres, 1, 1e-6f));
        FX_REQUIRE(scene->node_count == 1 && scene->mesh_count == 1 && scene->material_count == 1);
        const fx_import_node *node = &scene->nodes[0];
        FX_CHECK(strcmp(node->name, "Box") == 0 && node->mesh == 0);
        FX_CHECK(near(node->translation[0], 1, 1e-6f) && near(node->translation[1], 2, 1e-6f) && near(node->translation[2], 3, 1e-6f));
        const fx_import_mesh *mesh = &scene->meshes[0];
        FX_CHECK(mesh->index_count == 36 && mesh->vertex_count == 24 && mesh->surfaces[0].material == 0);
        FX_CHECK(near(mesh->bounds_min[0], -0.5f, 1e-6f) && near(mesh->bounds_max[2], 0.5f, 1e-6f));
        FX_CHECK(strcmp(scene->materials[0].name, "Red") == 0);
    }
    /* The two encodings are one scene. */
    FX_CHECK(binary->meshes[0].vertex_count == ascii->meshes[0].vertex_count);
    FX_CHECK(memcmp(binary->meshes[0].positions, ascii->meshes[0].positions, sizeof(float) * 3 * binary->meshes[0].vertex_count) == 0);
    FX_CHECK(memcmp(binary->meshes[0].indices, ascii->meshes[0].indices, sizeof(uint32_t) * binary->meshes[0].index_count) == 0);
    FX_CHECK(memcmp(binary->materials[0].base_color, ascii->materials[0].base_color, sizeof(float) * 4) == 0);
    fx_import_free(binary);
    fx_import_free(ascii);
    forget(&twin.binary);
    forget(&twin.ascii);
}

/* ------------------------------------------------------------ BC blocks */

static void bc_round_trips(void)
{
    enum { SIDE = BLOCK_TEST_SIDE, PIXELS = SIDE * SIDE };
    FX_CHECK(fx_import_compressed_size(FX_IMPORT_FORMAT_BC7, SIDE, SIDE) == PIXELS);
    FX_CHECK(fx_import_compressed_size(FX_IMPORT_FORMAT_BC5, 5, 3) == 2 * 16);
    FX_CHECK(fx_import_compressed_size(FX_IMPORT_FORMAT_RGBA8, 5, 3) == 5 * 3 * 4);
    uint8_t pixels[PIXELS * 4], back[PIXELS * 4], blocks[PIXELS];
    make_picture(pixels, SIDE);
    for (uint32_t pixel = 0; pixel < PIXELS; pixel++) pixels[pixel * 4 + 3] = (uint8_t)(pixel % SIDE * 16);

    /* BC7: colour and alpha, near. */
    FX_REQUIRE(fx_import_compress(FX_IMPORT_FORMAT_BC7, pixels, SIDE, SIDE, blocks) == FX_IMPORT_OK);
    FX_REQUIRE(fx_import_decompress(FX_IMPORT_FORMAT_BC7, blocks, SIDE, SIDE, back) == FX_IMPORT_OK);
    double total = 0;
    int worst = 0;
    for (uint32_t at = 0; at < PIXELS * 4; at++) {
        int off = abs((int)back[at] - (int)pixels[at]);
        total += off;
        worst = off > worst ? off : worst;
    }
    FX_CHECK(total / (PIXELS * 4) < 8 && worst <= 48);

    /* BC5: a normal map's x and y, each its own channel. */
    FX_REQUIRE(fx_import_compress(FX_IMPORT_FORMAT_BC5, pixels, SIDE, SIDE, blocks) == FX_IMPORT_OK);
    FX_REQUIRE(fx_import_decompress(FX_IMPORT_FORMAT_BC5, blocks, SIDE, SIDE, back) == FX_IMPORT_OK);
    worst = 0;
    for (uint32_t pixel = 0; pixel < PIXELS; pixel++)
        for (uint32_t channel = 0; channel < 2; channel++) {
            int off = abs((int)back[pixel * 4 + channel] - (int)pixels[pixel * 4 + channel]);
            worst = off > worst ? off : worst;
        }
    FX_CHECK(worst <= 8);

    /* BC6H: a warm light from a half to four, within a few hundredths. A
     * block's sixteen steps are spread as a half float's bits are, so one
     * that reaches down to nought has few of them above it. */
    float light[PIXELS * 4], light_back[PIXELS * 4];
    for (uint32_t pixel = 0; pixel < PIXELS; pixel++) {
        float strength = 0.5f + 3.5f * (float)(pixel % SIDE + pixel / SIDE) / (2 * (SIDE - 1));
        light[pixel * 4] = strength;
        light[pixel * 4 + 1] = strength * 0.7f;
        light[pixel * 4 + 2] = strength * 0.4f;
        light[pixel * 4 + 3] = 1;
    }
    FX_REQUIRE(fx_import_compress(FX_IMPORT_FORMAT_BC6H, light, SIDE, SIDE, blocks) == FX_IMPORT_OK);
    FX_REQUIRE(fx_import_decompress(FX_IMPORT_FORMAT_BC6H, blocks, SIDE, SIDE, light_back) == FX_IMPORT_OK);
    float most = 0;
    for (uint32_t pixel = 0; pixel < PIXELS; pixel++)
        for (uint32_t channel = 0; channel < 3; channel++) {
            float wanted = light[pixel * 4 + channel];
            most = fmaxf(most, fabsf(light_back[pixel * 4 + channel] - wanted) / (wanted + 0.25f));
        }
    FX_CHECK(most < 0.08f);

    /* A size not a whole number of blocks, and what is refused. */
    FX_CHECK(fx_import_compress(FX_IMPORT_FORMAT_BC7, pixels, 5, 3, blocks) == FX_IMPORT_OK);
    FX_CHECK(fx_import_decompress(FX_IMPORT_FORMAT_BC7, blocks, 5, 3, back) == FX_IMPORT_OK);
    FX_CHECK(fx_import_compress(FX_IMPORT_FORMAT_RGBA8, pixels, SIDE, SIDE, blocks) == FX_IMPORT_INVALID_ARGUMENT);
    FX_CHECK(fx_import_compress(FX_IMPORT_FORMAT_BC7, NULL, SIDE, SIDE, blocks) == FX_IMPORT_INVALID_ARGUMENT);
    memset(blocks, 0, 16);
    blocks[0] = 1;
    FX_CHECK(fx_import_decompress(FX_IMPORT_FORMAT_BC7, blocks, 4, 4, back) == FX_IMPORT_UNSUPPORTED_MODEL);
}

/* ------------------------------------------------------- Blender's FBX set */

static void fbx_set(const char *data)
{
    static const char *const names[] = { "static", "skinned", "morphs", "animated" };
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        char path[1024];
        bytes gltf, fbx, ascii;
        snprintf(path, sizeof path, "%s/Fbx/%s.glb", data, names[index]);
        FX_REQUIRE(read_file(path, &gltf));
        snprintf(path, sizeof path, "%s/Fbx/%s.fbx", data, names[index]);
        FX_REQUIRE(read_file(path, &fbx));
        snprintf(path, sizeof path, "%s/Fbx/%s_ascii.fbx", data, names[index]);
        FX_REQUIRE(read_file(path, &ascii));
        fx_import_scene *want = read_model(&gltf, 0), *binary = read_model(&fbx, 0), *text = read_model(&ascii, 0);
        FX_CHECK(binary->source == FX_IMPORT_SOURCE_FBX_BINARY && text->source == FX_IMPORT_SOURCE_FBX_ASCII);
        FX_CHECK(compare_fbx_with_gltf(binary, want, names[index]) == 0);
        FX_CHECK(compare_fbx_with_gltf(text, want, names[index]) == 0);
        if (strcmp(names[index], "animated") == 0) {
            /* Each animation stack a clip by its name, its bones' tracks in it. */
            const char *json = NULL;
            size_t length = 0;
            FX_REQUIRE(fx_import_clips(binary, FX_IMPORT_CLIPS_THIN, NULL, &json, &length) == FX_IMPORT_OK);
            FX_CHECK(strstr(json, "Wave\"") != NULL && strstr(json, "Bend\"") != NULL && strstr(json, "\"bone\":\"Mid\"") != NULL);
        }
        fx_import_free(want);
        fx_import_free(binary);
        fx_import_free(text);
        forget(&gltf);
        forget(&fbx);
        forget(&ascii);
    }
}

/* ------------------------------------------------- an avatar from outside */

static void outside_avatar(void)
{
    const char *path = getenv("FLUXION_TEST_VRM");
    if (path == NULL || path[0] == 0) {
        printf("FLUXION_TEST_VRM is not set: no avatar from outside is read\n");
        return;
    }
    bytes file;
    FX_REQUIRE(read_file(path, &file));
    fx_import_scene *scene = read_model(&file, FX_IMPORT_CLUSTER_LOD | FX_IMPORT_TOON);
    const fx_import_avatar *avatar = scene->avatar;
    FX_REQUIRE(avatar != NULL);
    FX_CHECK(avatar->human_bones[FX_HUMAN_HIPS] >= 0 && avatar->human_bones[FX_HUMAN_HEAD] >= 0);
    FX_CHECK(scene->mesh_count > 0 && scene->material_count > 0 && scene->skin_count > 0);
    uint32_t toon = 0, faces = 0;
    for (uint32_t at = 0; at < scene->material_count; at++) toon += scene->materials[at].mtoon != NULL;
    for (uint32_t mesh = 0; mesh < scene->mesh_count; mesh++) {
        FX_CHECK(scene->meshes[mesh].meshlet_count > 0 && scene->meshes[mesh].outline_normals != NULL);
        for (uint32_t surface = 0; surface < scene->meshes[mesh].surface_count; surface++)
            faces += scene->meshes[mesh].surfaces[surface].toon_part == FX_IMPORT_TOON_PART_FACE;
    }
    FX_CHECK(toon > 0);
    if (faces > 0) FX_CHECK(avatar->head.found);
    const char *json = NULL;
    size_t length = 0;
    FX_CHECK(fx_import_clips(scene, FX_IMPORT_CLIPS_THIN, NULL, &json, &length) == FX_IMPORT_OK);
    printf("the avatar from outside: %u meshes, %u materials (%u toon), %u bones, %u expressions, head %s\n", scene->mesh_count, scene->material_count, toon,
           scene->skins[0].joint_count, avatar->expression_count, avatar->head.found ? "found" : "not found");
    fx_import_free(scene);
    forget(&file);
}

int main(int argc, char **argv)
{
    detect_and_refuse();
    triangle_gltf();
    skinned_glb();
    grid_lod();
    vrm_avatar();
    vrma_motion();
    fbx_twins();
    bc_round_trips();
    if (argc > 1) fbx_set(argv[1]);
    else printf("no data folder given: Blender's FBX set is not read\n");
    outside_avatar();
    return fx_test_result("fluxion-import C API");
}
