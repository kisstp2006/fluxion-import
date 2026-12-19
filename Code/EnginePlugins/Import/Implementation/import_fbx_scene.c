/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* An FBX 7.x scene, made glTF's: its models as nodes, their transforms
 * worked out as FBX works them - offsets, pivots, pre- and post-rotations,
 * each rotation order - its meshes with every layer, triangulated and split
 * where their attributes differ, its geometric transforms baked into the
 * vertices, its skins and bind matrices, its blend shapes as morphs, its
 * materials as Blender's importer reads them and its textures, embedded or
 * beside it, and each animation stack sampled at the file's frame rate.
 * The file's axes are turned into glTF's and its unit made metres. */

#include <stdio.h>

#include "import_fbx.h"

/* FBX's time: this many ticks a second. */
#define TICKS_PER_SECOND 46186158000.0
#define DEGREES (PI_F / 180.0f)
/* An FBX unit is a centimetre, times UnitScaleFactor. */
#define CENTIMETRE 0.01f
/* More frames than this in one stack is a mistake. */
#define MAX_FRAMES 1000000u
#define MAX_MORPHS 128u
#define NO_OBJECT UINT32_MAX

enum {
    MAPPING_POLYGON_VERTEX,
    MAPPING_CONTROL_POINT,
    MAPPING_POLYGON,
    MAPPING_ALL_SAME,
    MAPPING_EDGE
};

/* An FBX key's interpolation, in KeyAttrFlags. */
enum {
    KEY_CONSTANT = 0x00000002,
    KEY_LINEAR = 0x00000004,
    KEY_CUBIC = 0x00000008,
    KEY_CONSTANT_NEXT = 0x00000100
};

typedef struct fbx_object {
    int64_t id;
    const fbx_node *node;
    const char *name;
    const char *kind;             /* Model, Geometry, Material, Deformer... */
    const char *subclass;         /* Mesh, LimbNode, Skin, Cluster... */
    const fbx_node *properties;   /* its Properties70 */
    const fbx_node *defaults;     /* its kind's template's */
    int32_t output;               /* its node, mesh, material, image, skin, or morph */
    int32_t owner;                /* a blend shape channel's mesh */
    uint32_t first_parent;
    uint32_t parent_count;
    uint32_t first_child;
    uint32_t child_count;
} fbx_object;

typedef struct fbx_link {
    uint32_t object;              /* the other end, or NO_OBJECT for the scene's root */
    const char *property;         /* an OP link's property, or NULL */
} fbx_link;

typedef struct fbx_reading {
    import_context *context;
    fx_import_scene *scene;
    const uint8_t *bytes;         /* the file, which a picture may lie in */
    size_t size;
    const fbx_node *root;
    fbx_object *objects;
    uint32_t object_count;
    uint32_t *table;              /* ids to objects, open addressed */
    uint32_t table_mask;
    fbx_link *parent_links;
    fbx_link *child_links;
    const fbx_node *globals;
    mat4 axes;                    /* the file's axes to glTF's */
    mat4 axes_inverse;
    bool mirrored;
    double frame_rate;
    list nodes;                   /* fx_import_node, models first */
    list images;
} fbx_reading;

static void bad(fbx_reading *reading) { import_fail(reading->context, FX_IMPORT_BAD_MODEL); }

/* ------------------------------------------------------------ the objects */

static uint32_t id_slot(int64_t id, uint32_t mask)
{
    uint64_t mixed = (uint64_t)id * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(mixed >> 32) & mask;
}

static uint32_t object_of(const fbx_reading *reading, int64_t id)
{
    for (uint32_t slot = id_slot(id, reading->table_mask);; slot = (slot + 1) & reading->table_mask) {
        uint32_t held = reading->table[slot];
        if (held == NO_OBJECT) return NO_OBJECT;
        if (reading->objects[held].id == id) return held;
    }
}

/* "Name\0\1Class" in a binary file, "Class::Name" in an ASCII one: the name. */
static const char *name_part(const fbx_property *property)
{
    const char *text = fbx_text(property, "");
    if (property != NULL && property->kind == 'S' && strlen(text) < property->count) return text;
    const char *split = strstr(text, "::");
    return split != NULL ? split + 2 : text;
}

static const fbx_node *template_of(const fbx_node *root, const char *kind)
{
    const fbx_node *definitions = fbx_child(root, "Definitions");
    for (uint32_t at = 0; definitions != NULL && at < definitions->child_count; at++) {
        const fbx_node *type = &definitions->children[at];
        if (strcmp(type->name, "ObjectType") != 0 || strcmp(fbx_text(fbx_property_at(type, 0), ""), kind) != 0) continue;
        return fbx_child(fbx_child(type, "PropertyTemplate"), "Properties70");
    }
    return NULL;
}

static void index_objects(fbx_reading *reading)
{
    import_context *context = reading->context;
    const fbx_node *objects = fbx_child(reading->root, "Objects");
    uint32_t count = objects != NULL ? objects->child_count : 0;
    reading->objects = SCRATCH_ARRAY(context, fbx_object, count + 1);
    uint32_t size = 16;
    while (size < count * 2) size *= 2;
    reading->table = SCRATCH_ARRAY(context, uint32_t, size);
    memset(reading->table, 0xFF, sizeof(uint32_t) * size);
    reading->table_mask = size - 1;
    /* Each kind's template, looked up once. */
    struct { const char *kind; const fbx_node *defaults; } known[32];
    uint32_t known_count = 0;
    for (uint32_t at = 0; at < count; at++) {
        const fbx_node *node = &objects->children[at];
        fbx_object *object = &reading->objects[reading->object_count];
        memset(object, 0, sizeof *object);
        object->node = node;
        object->id = fbx_integer(fbx_property_at(node, 0), 0);
        object->name = name_part(fbx_property_at(node, 1));
        object->kind = node->name;
        object->subclass = fbx_text(fbx_property_at(node, 2), "");
        object->properties = fbx_child(node, "Properties70");
        object->output = FX_IMPORT_NONE;
        object->owner = FX_IMPORT_NONE;
        uint32_t found = 0;
        while (found < known_count && strcmp(known[found].kind, node->name) != 0) found++;
        if (found == known_count && known_count < 32) {
            known[known_count].kind = node->name;
            known[known_count++].defaults = template_of(reading->root, node->name);
        }
        object->defaults = found < known_count ? known[found].defaults : template_of(reading->root, node->name);
        uint32_t slot = id_slot(object->id, reading->table_mask);
        while (reading->table[slot] != NO_OBJECT && reading->objects[reading->table[slot]].id != object->id) slot = (slot + 1) & reading->table_mask;
        if (reading->table[slot] != NO_OBJECT) continue;
        reading->table[slot] = reading->object_count++;
    }
}

/* Connections: each object's parents and children, in the file's order. */
static void index_links(fbx_reading *reading)
{
    import_context *context = reading->context;
    const fbx_node *connections = fbx_child(reading->root, "Connections");
    uint32_t count = connections != NULL ? connections->child_count : 0;
    uint32_t *children = SCRATCH_ARRAY(context, uint32_t, count + 1), *parents = SCRATCH_ARRAY(context, uint32_t, count + 1);
    const char **properties = SCRATCH_ARRAY(context, const char *, count + 1);
    uint32_t made = 0;
    for (uint32_t at = 0; at < count; at++) {
        const fbx_node *link = &connections->children[at];
        if (strcmp(link->name, "C") != 0 && strcmp(link->name, "Connect") != 0) continue;
        uint32_t child = object_of(reading, fbx_integer(fbx_property_at(link, 1), 0));
        int64_t parent_id = fbx_integer(fbx_property_at(link, 2), 0);
        uint32_t parent = parent_id == 0 ? NO_OBJECT : object_of(reading, parent_id);
        if (child == NO_OBJECT || (parent == NO_OBJECT && parent_id != 0)) continue;
        children[made] = child;
        parents[made] = parent;
        properties[made++] = fbx_text(fbx_property_at(link, 3), NULL);
    }
    for (uint32_t at = 0; at < made; at++) {
        reading->objects[children[at]].parent_count++;
        if (parents[at] != NO_OBJECT) reading->objects[parents[at]].child_count++;
    }
    uint32_t parent_at = 0, child_at = 0;
    for (uint32_t at = 0; at < reading->object_count; at++) {
        fbx_object *object = &reading->objects[at];
        object->first_parent = parent_at;
        object->first_child = child_at;
        parent_at += object->parent_count;
        child_at += object->child_count;
        object->parent_count = object->child_count = 0;
    }
    reading->parent_links = SCRATCH_ARRAY(context, fbx_link, parent_at + 1);
    reading->child_links = SCRATCH_ARRAY(context, fbx_link, child_at + 1);
    for (uint32_t at = 0; at < made; at++) {
        fbx_object *child = &reading->objects[children[at]];
        reading->parent_links[child->first_parent + child->parent_count++] = (fbx_link){ parents[at], properties[at] };
        if (parents[at] == NO_OBJECT) continue;
        fbx_object *parent = &reading->objects[parents[at]];
        reading->child_links[parent->first_child + parent->child_count++] = (fbx_link){ children[at], properties[at] };
    }
}

static bool is_kind(const fbx_object *object, const char *kind) { return strcmp(object->kind, kind) == 0; }
static bool is_subclass(const fbx_object *object, const char *subclass) { return strcmp(object->subclass, subclass) == 0; }

/* The object's `at`th child of `kind`, from `*cursor` on. */
static const fbx_object *next_child(const fbx_reading *reading, const fbx_object *object, const char *kind, uint32_t *cursor, const char **property)
{
    for (; *cursor < object->child_count; (*cursor)++) {
        const fbx_link *link = &reading->child_links[object->first_child + *cursor];
        const fbx_object *child = &reading->objects[link->object];
        if (kind != NULL && !is_kind(child, kind)) continue;
        if (property != NULL) *property = link->property;
        (*cursor)++;
        return child;
    }
    return NULL;
}

static const fbx_object *next_parent(const fbx_reading *reading, const fbx_object *object, const char *kind, uint32_t *cursor, const char **property)
{
    for (; *cursor < object->parent_count; (*cursor)++) {
        const fbx_link *link = &reading->parent_links[object->first_parent + *cursor];
        if (link->object == NO_OBJECT) continue;
        const fbx_object *parent = &reading->objects[link->object];
        if (kind != NULL && !is_kind(parent, kind)) continue;
        if (property != NULL) *property = link->property;
        (*cursor)++;
        return parent;
    }
    return NULL;
}

/* ------------------------------------------------------------ properties */

static const fbx_node *find_p(const fbx_node *properties, const char *name)
{
    for (uint32_t at = 0; properties != NULL && at < properties->child_count; at++) {
        const fbx_node *held = &properties->children[at];
        if (held->property_count > 0 && strcmp(fbx_text(&held->properties[0], ""), name) == 0) return held;
    }
    return NULL;
}

/* An object's property `name`: its own, or its kind's template's. Its value is from the fifth on. */
static const fbx_node *property_of(const fbx_object *object, const char *name)
{
    const fbx_node *held = find_p(object->properties, name);
    return held != NULL ? held : find_p(object->defaults, name);
}

static double number_of(const fbx_object *object, const char *name, double fallback)
{
    return fbx_number(fbx_property_at(property_of(object, name), 4), fallback);
}

static int64_t integer_of(const fbx_object *object, const char *name, int64_t fallback)
{
    return fbx_integer(fbx_property_at(property_of(object, name), 4), fallback);
}

static vec3 vector_of(const fbx_object *object, const char *name, vec3 fallback)
{
    const fbx_node *held = property_of(object, name);
    if (held == NULL || held->property_count < 7) return fallback;
    return v3((float)fbx_number(&held->properties[4], fallback.x), (float)fbx_number(&held->properties[5], fallback.y),
              (float)fbx_number(&held->properties[6], fallback.z));
}

static double global_number(const fbx_reading *reading, const char *name, double fallback)
{
    return fbx_number(fbx_property_at(find_p(reading->globals, name), 4), fallback);
}

/* ------------------------------------------------------------ transforms */

static mat4 translation_matrix(vec3 by) { return mat4_from_trs(by, (quat){ 0, 0, 0, 1 }, v3(1, 1, 1)); }
static mat4 rotation_matrix(quat by) { return mat4_from_trs(v3(0, 0, 0), by, v3(1, 1, 1)); }
static mat4 scale_matrix(vec3 by) { return mat4_from_trs(v3(0, 0, 0), (quat){ 0, 0, 0, 1 }, by); }

static quat axis_turn(uint32_t axis, float degrees)
{
    float half = degrees * DEGREES * 0.5f;
    quat out = { 0, 0, 0, cosf(half) };
    if (axis == 0) out.x = sinf(half);
    else if (axis == 1) out.y = sinf(half);
    else out.z = sinf(half);
    return out;
}

/* Euler angles in degrees, turned about their axes in FBX's order: XYZ
 * turns about X first. */
static quat euler(vec3 degrees, int64_t order)
{
    static const uint8_t orders[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 2, 0 }, { 1, 0, 2 }, { 2, 0, 1 }, { 2, 1, 0 } };
    const uint8_t *axes = orders[order >= 0 && order < 6 ? order : 0];
    const float angles[3] = { degrees.x, degrees.y, degrees.z };
    quat out = axis_turn(axes[0], angles[axes[0]]);
    out = quat_mul(axis_turn(axes[1], angles[axes[1]]), out);
    return quat_mul(axis_turn(axes[2], angles[axes[2]]), out);
}

/* A model's local matrix as FBX works it out, from its place, turn and size:
 * T * Roff * Rp * Rpre * R * Rpost^-1 * Rp^-1 * Soff * Sp * S * Sp^-1. */
static mat4 model_matrix(const fbx_object *model, vec3 translation, vec3 rotation, vec3 scaling)
{
    vec3 zero = v3(0, 0, 0);
    vec3 rotation_offset = vector_of(model, "RotationOffset", zero), rotation_pivot = vector_of(model, "RotationPivot", zero);
    vec3 scaling_offset = vector_of(model, "ScalingOffset", zero), scaling_pivot = vector_of(model, "ScalingPivot", zero);
    quat pre = euler(vector_of(model, "PreRotation", zero), 0), post = euler(vector_of(model, "PostRotation", zero), 0);
    quat turn = euler(rotation, integer_of(model, "RotationOrder", 0));
    mat4 out = translation_matrix(translation);
    out = mat4_mul(out, translation_matrix(rotation_offset));
    out = mat4_mul(out, translation_matrix(rotation_pivot));
    out = mat4_mul(out, rotation_matrix(quat_mul(quat_mul(pre, turn), (quat){ -post.x, -post.y, -post.z, post.w })));
    out = mat4_mul(out, translation_matrix(v3_scale(rotation_pivot, -1)));
    out = mat4_mul(out, translation_matrix(scaling_offset));
    out = mat4_mul(out, translation_matrix(scaling_pivot));
    out = mat4_mul(out, scale_matrix(scaling));
    return mat4_mul(out, translation_matrix(v3_scale(scaling_pivot, -1)));
}

static mat4 model_rest(const fbx_object *model)
{
    return model_matrix(model, vector_of(model, "Lcl Translation", v3(0, 0, 0)), vector_of(model, "Lcl Rotation", v3(0, 0, 0)),
                        vector_of(model, "Lcl Scaling", v3(1, 1, 1)));
}

/* A matrix of the file's space in glTF's. */
static mat4 converted(const fbx_reading *reading, mat4 matrix) { return mat4_mul(mat4_mul(reading->axes, matrix), reading->axes_inverse); }

static void store_trs(mat4 matrix, float *translation, float *rotation, float *scale)
{
    vec3 place, size;
    quat turn;
    mat4_decompose(matrix, &place, &turn, &size);
    v3_store(place, translation);
    rotation[0] = turn.x, rotation[1] = turn.y, rotation[2] = turn.z, rotation[3] = turn.w;
    v3_store(size, scale);
}

/* The file's axes, as GlobalSettings says them, to glTF's: +Y up, +Z front, +X across. */
static void read_axes(fbx_reading *reading)
{
    int64_t up = (int64_t)global_number(reading, "UpAxis", 1), up_sign = (int64_t)global_number(reading, "UpAxisSign", 1);
    int64_t front = (int64_t)global_number(reading, "FrontAxis", 2), front_sign = (int64_t)global_number(reading, "FrontAxisSign", 1);
    int64_t coord = (int64_t)global_number(reading, "CoordAxis", 0), coord_sign = (int64_t)global_number(reading, "CoordAxisSign", 1);
    reading->axes = mat4_identity();
    if (up < 0 || up > 2 || front < 0 || front > 2 || coord < 0 || coord > 2 || up == front || up == coord || front == coord) {
        import_note(reading->context, "the file's axes are not three: it is read as Y up, Z front");
    } else {
        mat4 axes;
        memset(&axes, 0, sizeof axes);
        /* Row r of the matrix takes the file's axis to glTF's axis r: element [column * 4 + row]. */
        axes.m[coord * 4 + 0] = coord_sign < 0 ? -1.0f : 1.0f;
        axes.m[up * 4 + 1] = up_sign < 0 ? -1.0f : 1.0f;
        axes.m[front * 4 + 2] = front_sign < 0 ? -1.0f : 1.0f;
        axes.m[15] = 1;
        reading->axes = axes;
    }
    mat4_invert(reading->axes, &reading->axes_inverse);
    const float *m = reading->axes.m;
    float determinant = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);
    reading->mirrored = determinant < 0;
    mat4 identity = mat4_identity();
    reading->scene->axes_converted = memcmp(m, identity.m, sizeof(float) * 16) != 0;
}

static double frame_rate_of(const fbx_reading *reading)
{
    static const double rates[] = { 0, 120, 100, 60, 50, 48, 30, 30, 29.97, 29.97, 25, 24, 1000, 23.976, 0, 96, 72, 59.94, 119.88 };
    int64_t mode = (int64_t)global_number(reading, "TimeMode", 0);
    double custom = global_number(reading, "CustomFrameRate", 0);
    double rate = mode >= 0 && mode < (int64_t)(sizeof rates / sizeof rates[0]) ? rates[mode] : 0;
    if (rate <= 0) rate = custom > 0 ? custom : 24;
    return rate;
}

/* ---------------------------------------------------------------- nodes */

static void read_models(fbx_reading *reading)
{
    import_context *context = reading->context;
    for (uint32_t at = 0; at < reading->object_count; at++) {
        fbx_object *model = &reading->objects[at];
        if (!is_kind(model, "Model")) continue;
        model->output = (int32_t)reading->nodes.count;
        fx_import_node *node = LIST_PUSH(context->scratch, &reading->nodes, fx_import_node);
        memset(node, 0, sizeof *node);
        char *name = model->name[0] != 0 ? arena_text(context->keep, model->name, strlen(model->name)) : arena_format(context->keep, "Node %u", model->output);
        if (name == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
        for (char *letter = name; *letter != 0; letter++)
            if (*letter == '/') *letter = '_';
        node->name = name;
        node->parent = FX_IMPORT_NONE;
        node->mesh = node->skin = node->camera = node->light = FX_IMPORT_NONE;
        store_trs(converted(reading, model_rest(model)), node->translation, node->rotation, node->scale);
    }
    for (uint32_t at = 0; at < reading->object_count; at++) {
        const fbx_object *model = &reading->objects[at];
        if (model->output < 0) continue;
        uint32_t cursor = 0;
        const fbx_object *parent = next_parent(reading, model, "Model", &cursor, NULL);
        if (parent != NULL && parent->output >= 0 && parent != model) LIST_AT(reading->nodes, fx_import_node)[model->output].parent = parent->output;
    }
}

/* A node under node `parent` that holds what FBX keeps on the model but
 * glTF turns another way: a camera, which FBX points along +X, or a light,
 * along -Y. */
static fx_import_node *helper_node(fbx_reading *reading, int32_t parent, const char *what, quat turn)
{
    fx_import_node *node = LIST_PUSH(reading->context->scratch, &reading->nodes, fx_import_node);
    memset(node, 0, sizeof *node);
    fx_import_node *above = &LIST_AT(reading->nodes, fx_import_node)[parent];
    node->name = arena_format(reading->context->keep, "%s.%s", above->name, what);
    node->parent = parent;
    node->mesh = node->skin = node->camera = node->light = FX_IMPORT_NONE;
    node->rotation[0] = turn.x, node->rotation[1] = turn.y, node->rotation[2] = turn.z, node->rotation[3] = turn.w;
    node->scale[0] = node->scale[1] = node->scale[2] = 1;
    return node;
}

static void read_attributes(fbx_reading *reading)
{
    import_context *context = reading->context;
    list cameras = { 0 }, lights = { 0 };
    for (uint32_t at = 0; at < reading->object_count; at++) {
        const fbx_object *attribute = &reading->objects[at];
        if (!is_kind(attribute, "NodeAttribute")) continue;
        bool camera = is_subclass(attribute, "Camera"), light = is_subclass(attribute, "Light");
        if (!camera && !light) continue;
        uint32_t cursor = 0;
        for (const fbx_object *model; (model = next_parent(reading, attribute, "Model", &cursor, NULL)) != NULL;) {
            if (model->output < 0) continue;
            if (camera) {
                fx_import_camera made;
                memset(&made, 0, sizeof made);
                made.name = arena_text(context->keep, model->name, strlen(model->name));
                float aspect_width = (float)number_of(attribute, "AspectWidth", 0), aspect_height = (float)number_of(attribute, "AspectHeight", 0);
                made.aspect = aspect_width > 0 && aspect_height > 0 ? aspect_width / aspect_height : 0;
                float focal = (float)number_of(attribute, "FocalLength", 0), film = (float)number_of(attribute, "FilmHeight", 0);
                /* The film's height in inches, the lens's length in millimetres. */
                made.yfov = focal > 0 && film > 0 ? 2 * atanf(film * 25.4f * 0.5f / focal) : (float)number_of(attribute, "FieldOfViewY", 40) * DEGREES;
                made.znear = (float)number_of(attribute, "NearPlane", 10);
                made.zfar = (float)number_of(attribute, "FarPlane", 4000);
                if (integer_of(attribute, "CameraProjectionType", 0) == 1) {
                    made.orthographic = 1;
                    made.ymag = (float)number_of(attribute, "OrthoZoom", 1);
                }
                /* glTF's camera looks along -Z: turned a quarter about Y to look along FBX's +X. */
                fx_import_node *node = helper_node(reading, model->output, "camera", axis_turn(1, -90));
                node->camera = (int32_t)cameras.count;
                *LIST_PUSH(context->scratch, &cameras, fx_import_camera) = made;
            } else {
                fx_import_light made;
                memset(&made, 0, sizeof made);
                made.name = arena_text(context->keep, model->name, strlen(model->name));
                int64_t type = integer_of(attribute, "LightType", 0);
                made.kind = type == 1 ? FX_IMPORT_LIGHT_DIRECTIONAL : type == 2 ? FX_IMPORT_LIGHT_SPOT : FX_IMPORT_LIGHT_POINT;
                if (type > 2) import_note(context, "the light %s is an area or volume light: it is read as a point light", model->name);
                vec3 color = vector_of(attribute, "Color", v3(1, 1, 1));
                v3_store(color, made.color);
                made.intensity = (float)number_of(attribute, "Intensity", 100) / 100.0f;
                /* FBX's cone angles are across the cone. */
                made.outer_cone = (float)number_of(attribute, "OuterAngle", 45) * 0.5f * DEGREES;
                made.inner_cone = (float)number_of(attribute, "InnerAngle", 0) * 0.5f * DEGREES;
                fx_import_node *node = helper_node(reading, model->output, "light", axis_turn(0, -90));
                node->light = (int32_t)lights.count;
                *LIST_PUSH(context->scratch, &lights, fx_import_light) = made;
            }
        }
    }
    fx_import_camera *kept_cameras = KEEP_ARRAY(context, fx_import_camera, cameras.count + 1);
    if (cameras.count > 0) memcpy(kept_cameras, cameras.items, sizeof(fx_import_camera) * cameras.count);
    fx_import_light *kept_lights = KEEP_ARRAY(context, fx_import_light, lights.count + 1);
    if (lights.count > 0) memcpy(kept_lights, lights.items, sizeof(fx_import_light) * lights.count);
    reading->scene->cameras = kept_cameras;
    reading->scene->camera_count = cameras.count;
    reading->scene->lights = kept_lights;
    reading->scene->light_count = lights.count;
}

/* ------------------------------------------------------------- materials */

static int base64_value(char digit)
{
    if (digit >= 'A' && digit <= 'Z') return digit - 'A';
    if (digit >= 'a' && digit <= 'z') return digit - 'a' + 26;
    if (digit >= '0' && digit <= '9') return digit - '0' + 52;
    if (digit == '+') return 62;
    if (digit == '/') return 63;
    return -1;
}

/* A Video's embedded file: raw bytes in a binary file, base64 in an ASCII
 * one, maybe in several strings. NULL for none. */
static const uint8_t *video_content(fbx_reading *reading, const fbx_object *video, uint32_t *size)
{
    const fbx_node *content = fbx_child(video->node, "Content");
    *size = 0;
    if (content == NULL || content->property_count == 0) return NULL;
    if (content->properties[0].kind == 'R') {
        if (content->properties[0].count == 0) return NULL;
        *size = content->properties[0].count;
        return content->properties[0].as.bytes;
    }
    size_t total = 0;
    for (uint32_t at = 0; at < content->property_count; at++)
        if (content->properties[at].kind == 'S') total += content->properties[at].count;
    if (total == 0) return NULL;
    uint8_t *out = import_scratch(reading->context, total / 4 * 3 + 3);
    uint32_t bits = 0, held = 0, written = 0;
    for (uint32_t at = 0; at < content->property_count; at++) {
        const fbx_property *part = &content->properties[at];
        if (part->kind != 'S') continue;
        for (uint32_t letter = 0; letter < part->count; letter++) {
            int value = base64_value(part->as.text[letter]);
            if (value < 0) continue;
            bits = bits << 6 | (uint32_t)value;
            held += 6;
            if (held >= 8) {
                held -= 8;
                out[written++] = (uint8_t)(bits >> held);
            }
        }
    }
    *size = written;
    return written > 0 ? out : NULL;
}

static const char *mime_of(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (dot == NULL) return "";
    char extension[8] = { 0 };
    for (size_t at = 0; at < sizeof extension - 1 && dot[1 + at] != 0; at++) extension[at] = (char)(dot[1 + at] | 0x20);
    if (strcmp(extension, "png") == 0) return "image/png";
    if (strcmp(extension, "jpg") == 0 || strcmp(extension, "jpeg") == 0) return "image/jpeg";
    return "";
}

/* The picture a texture shows: its Video's, or its own file's, read once. */
static int32_t texture_image(fbx_reading *reading, fbx_object *texture)
{
    import_context *context = reading->context;
    uint32_t cursor = 0;
    fbx_object *video = (fbx_object *)next_child(reading, texture, "Video", &cursor, NULL);
    fbx_object *source = video != NULL ? video : texture;
    if (source->output >= 0) return source->output;
    const char *relative = fbx_text(fbx_value(source->node, "RelativeFilename"), "");
    const char *absolute = fbx_text(fbx_value(source->node, video != NULL ? "Filename" : "FileName"), "");
    if (relative[0] == 0 && video != NULL) relative = fbx_text(fbx_value(texture->node, "RelativeFilename"), "");
    if (absolute[0] == 0 && video != NULL) absolute = fbx_text(fbx_value(texture->node, "FileName"), "");
    fx_import_image image;
    memset(&image, 0, sizeof image);
    image.name = arena_text(context->keep, source->name, strlen(source->name));
    const char *path = relative[0] != 0 ? relative : absolute;
    image.mime_type = mime_of(path);
    uint32_t size = 0;
    const uint8_t *bytes = video != NULL ? video_content(reading, video, &size) : NULL;
    bool fetched = false;
    if (bytes == NULL && path[0] != 0) {
        char *uri = arena_text(context->keep, path, strlen(path));
        for (char *letter = uri; *letter != 0; letter++)
            if (*letter == '\\') *letter = '/';
        image.uri = uri;
        if (reading->context->scene->options.flags & FX_IMPORT_FETCH_IMAGES) {
            size_t length = 0;
            bytes = import_fetch(context, context->keep, uri, &length);
            if (bytes == NULL && absolute[0] != 0 && absolute != path) bytes = import_fetch(context, context->keep, absolute, &length);
            if (bytes == NULL) import_note(context, "the picture %s did not read", uri);
            size = (uint32_t)length;
            fetched = bytes != NULL;
        }
    }
    if (bytes != NULL) {
        /* Fetched into the scene's memory, or inside the caller's bytes, which it lends: pointed at, not copied. */
        bool lent = fetched ||
                    ((context->scene->options.flags & FX_IMPORT_BORROW_BYTES) && bytes >= reading->bytes && bytes + size <= reading->bytes + reading->size);
        uint8_t *kept = lent ? NULL : KEEP_ARRAY(context, uint8_t, size + 1);
        if (kept != NULL) memcpy(kept, bytes, size);
        image.encoded = lent ? bytes : kept;
        image.encoded_size = size;
    }
    source->output = (int32_t)reading->images.count;
    *LIST_PUSH(context->scratch, &reading->images, fx_import_image) = image;
    return source->output;
}

static fx_import_texture_ref texture_ref(fbx_reading *reading, fbx_object *texture)
{
    fx_import_texture_ref out = no_texture();
    out.image = texture_image(reading, texture);
    vec3 translation = vector_of(texture, "Translation", v3(0, 0, 0)), scaling = vector_of(texture, "Scaling", v3(1, 1, 1));
    out.offset[0] = translation.x, out.offset[1] = translation.y;
    out.scale[0] = scaling.x, out.scale[1] = scaling.y;
    out.rotation = vector_of(texture, "Rotation", v3(0, 0, 0)).z * DEGREES;
    if (integer_of(texture, "WrapModeU", 0) == 1) out.sampler |= FX_IMPORT_SAMPLER_CLAMP_U;
    if (integer_of(texture, "WrapModeV", 0) == 1) out.sampler |= FX_IMPORT_SAMPLER_CLAMP_V;
    return out;
}

/* A material as Blender's importer reads it into its Principled BSDF, and
 * its glTF writer writes that. */
static void read_material(fbx_reading *reading, fbx_object *object, fx_import_material *out)
{
    import_context *context = reading->context;
    memset(out, 0, sizeof *out);
    out->name = arena_text(context->keep, object->name, strlen(object->name));
    vec3 diffuse = vector_of(object, "DiffuseColor", v3(0.8f, 0.8f, 0.8f));
    v3_store(diffuse, out->base_color);
    out->base_color[3] = (float)number_of(object, "Opacity", 1 - number_of(object, "TransparencyFactor", 0));
    out->metallic = clampf((float)number_of(object, "ReflectionFactor", 0), 0, 1);
    float shininess = (float)number_of(object, "Shininess", number_of(object, "ShininessExponent", 20));
    out->roughness = clampf(1 - sqrtf(maxf(shininess, 0)) / 10, 0, 1);
    vec3 emissive = vector_of(object, "EmissiveColor", v3(0, 0, 0));
    float strength = (float)number_of(object, "EmissiveFactor", 1);
    out->emissive_strength = 1;
    if (strength > 1) {
        out->emissive_strength = strength;
        out->extensions |= FX_IMPORT_MATERIAL_EMISSIVE_STRENGTH;
    } else {
        emissive = v3_scale(emissive, strength);
    }
    v3_store(emissive, out->emissive);
    out->normal_scale = 1;
    out->occlusion_strength = 1;
    out->alpha_cutoff = 0.5f;
    out->ior = 1.5f;
    out->specular = 1;
    out->specular_color[0] = out->specular_color[1] = out->specular_color[2] = 1;
    out->attenuation_color[0] = out->attenuation_color[1] = out->attenuation_color[2] = 1;
    out->iridescence_ior = 1.3f;
    out->iridescence_thickness_min = 100;
    out->iridescence_thickness_max = 400;
    fx_import_texture_ref *refs[] = {
        &out->base_color_texture, &out->metallic_roughness_texture, &out->normal_texture, &out->occlusion_texture, &out->emissive_texture,
        &out->specular_texture, &out->specular_color_texture, &out->clearcoat_texture, &out->clearcoat_roughness_texture,
        &out->clearcoat_normal_texture, &out->sheen_color_texture, &out->sheen_roughness_texture, &out->transmission_texture,
        &out->thickness_texture, &out->iridescence_texture, &out->iridescence_thickness_texture, &out->anisotropy_texture,
    };
    for (size_t at = 0; at < sizeof refs / sizeof refs[0]; at++) *refs[at] = no_texture();
    bool see_through = out->base_color[3] < 1;
    uint32_t cursor = 0;
    const char *property = NULL;
    for (fbx_object *texture; (texture = (fbx_object *)next_child(reading, object, "Texture", &cursor, &property)) != NULL;) {
        if (property == NULL) continue;
        if (strcmp(property, "DiffuseColor") == 0) {
            out->base_color_texture = texture_ref(reading, texture);
        } else if (strcmp(property, "NormalMap") == 0 || strcmp(property, "Bump") == 0) {
            out->normal_texture = texture_ref(reading, texture);
        } else if (strcmp(property, "EmissiveColor") == 0 || strcmp(property, "EmissiveFactor") == 0) {
            out->emissive_texture = texture_ref(reading, texture);
            if (out->emissive[0] + out->emissive[1] + out->emissive[2] <= 0) out->emissive[0] = out->emissive[1] = out->emissive[2] = 1;
        } else if (strcmp(property, "TransparentColor") == 0 || strcmp(property, "TransparencyFactor") == 0) {
            see_through = true;
        } else {
            import_note(context, "the material %s's %s picture is not read", out->name, property);
        }
    }
    out->alpha_mode = see_through ? FX_IMPORT_ALPHA_BLEND : FX_IMPORT_ALPHA_OPAQUE;
}

static void read_materials(fbx_reading *reading)
{
    import_context *context = reading->context;
    uint32_t count = 0;
    for (uint32_t at = 0; at < reading->object_count; at++) count += is_kind(&reading->objects[at], "Material");
    fx_import_material *made = KEEP_ARRAY(context, fx_import_material, count + 1);
    uint32_t index = 0;
    for (uint32_t at = 0; at < reading->object_count; at++) {
        fbx_object *object = &reading->objects[at];
        if (!is_kind(object, "Material")) continue;
        object->output = (int32_t)index;
        read_material(reading, object, &made[index++]);
    }
    reading->scene->materials = made;
    reading->scene->material_count = count;
}

/* ---------------------------------------------------------------- meshes */

/* One layer element: its values and how a polygon's corner finds its own. */
typedef struct layer {
    bool present;
    int mapping;
    bool indexed;
    const double *values;
    uint32_t value_count;
    uint32_t width;
    const int32_t *indices;
    uint32_t index_count;
} layer;

static int mapping_of(const char *text)
{
    if (strcmp(text, "ByPolygonVertex") == 0) return MAPPING_POLYGON_VERTEX;
    if (strcmp(text, "ByVertice") == 0 || strcmp(text, "ByVertex") == 0 || strcmp(text, "ByControlPoint") == 0) return MAPPING_CONTROL_POINT;
    if (strcmp(text, "ByPolygon") == 0) return MAPPING_POLYGON;
    if (strcmp(text, "AllSame") == 0) return MAPPING_ALL_SAME;
    return MAPPING_EDGE;
}

/* The `nth` element called `element` of the geometry, with its values
 * `values` (`width` numbers each) and their indices `indices`. */
static layer read_layer(fbx_reading *reading, const fbx_node *geometry, const char *element, uint32_t nth, const char *values, const char *indices, uint32_t width)
{
    layer out;
    memset(&out, 0, sizeof out);
    uint32_t seen = 0;
    for (uint32_t at = 0; at < geometry->child_count; at++) {
        const fbx_node *held = &geometry->children[at];
        if (strcmp(held->name, element) != 0 || seen++ != nth) continue;
        out.mapping = mapping_of(fbx_text(fbx_value(held, "MappingInformationType"), "ByPolygonVertex"));
        const char *reference = fbx_text(fbx_value(held, "ReferenceInformationType"), "Direct");
        out.indexed = strcmp(reference, "IndexToDirect") == 0 || strcmp(reference, "Index") == 0;
        out.values = fbx_doubles(reading->context, fbx_value(held, values), &out.value_count);
        out.width = width;
        out.value_count = width > 0 ? out.value_count / width : out.value_count;
        if (out.indexed && indices != NULL) out.indices = fbx_ints(reading->context, fbx_value(held, indices), &out.index_count);
        if (out.indexed && indices == NULL) out.indexed = false;
        out.present = out.values != NULL && out.value_count > 0;
        if (out.mapping == MAPPING_EDGE) {
            import_note(reading->context, "a %s is given by edge, which is not read", element);
            out.present = false;
        }
        break;
    }
    return out;
}

/* The value of `element` at a polygon's corner, or NULL for none. */
static const double *layer_value(const layer *element, uint32_t corner, uint32_t polygon, uint32_t control)
{
    if (!element->present) return NULL;
    uint32_t index = element->mapping == MAPPING_POLYGON_VERTEX ? corner : element->mapping == MAPPING_CONTROL_POINT ? control
                   : element->mapping == MAPPING_POLYGON ? polygon : 0;
    if (element->indexed) {
        if (index >= element->index_count) return NULL;
        int32_t held = element->indices[index];
        if (held < 0) return NULL;
        index = (uint32_t)held;
    }
    return index < element->value_count ? element->values + (size_t)index * element->width : NULL;
}

/* An integer layer - materials, smoothing - at a polygon. */
static int32_t layer_integer(fbx_reading *reading, const fbx_node *geometry, const char *element, const char *values, uint32_t polygon, const int32_t **cache, uint32_t *count, int *mapping)
{
    if (*cache == NULL) {
        const fbx_node *held = NULL;
        for (uint32_t at = 0; at < geometry->child_count && held == NULL; at++)
            if (strcmp(geometry->children[at].name, element) == 0) held = &geometry->children[at];
        *mapping = held != NULL ? mapping_of(fbx_text(fbx_value(held, "MappingInformationType"), "AllSame")) : MAPPING_ALL_SAME;
        *cache = held != NULL ? fbx_ints(reading->context, fbx_value(held, values), count) : NULL;
        if (*cache == NULL) {
            static const int32_t none = -1;
            *cache = &none;
            *count = 0;
        }
    }
    if (*count == 0) return -1;
    uint32_t index = *mapping == MAPPING_POLYGON ? polygon : 0;
    return index < *count ? (*cache)[index] : (*cache)[0];
}

/* A polygon's corners as triangles: a quad split along its first diagonal
 * unless that leaves it folded, as Blender does; past four, ear by ear. */
static uint32_t triangulate(const float *points, const uint32_t *corners, uint32_t count, uint32_t *out, uint32_t *scratch)
{
    if (count < 3) return 0;
    if (count == 3) {
        out[0] = 0, out[1] = 1, out[2] = 2;
        return 1;
    }
    vec3 p[4];
    if (count == 4) {
        for (uint32_t at = 0; at < 4; at++) p[at] = v3_load(points + (size_t)corners[at] * 3);
        vec3 first = v3_cross(v3_sub(p[1], p[0]), v3_sub(p[2], p[0])), second = v3_cross(v3_sub(p[2], p[0]), v3_sub(p[3], p[0]));
        if (v3_dot(first, second) < 0) {
            static const uint32_t other[6] = { 0, 1, 3, 1, 2, 3 };
            memcpy(out, other, sizeof other);
        } else {
            static const uint32_t usual[6] = { 0, 1, 2, 0, 2, 3 };
            memcpy(out, usual, sizeof usual);
        }
        return 2;
    }
    /* Ear clipping in the plane the polygon faces most. */
    vec3 normal = v3(0, 0, 0);
    for (uint32_t at = 0; at < count; at++) {
        vec3 here = v3_load(points + (size_t)corners[at] * 3), next = v3_load(points + (size_t)corners[(at + 1) % count] * 3);
        normal = v3_add(normal, v3((here.y - next.y) * (here.z + next.z), (here.z - next.z) * (here.x + next.x), (here.x - next.x) * (here.y + next.y)));
    }
    uint32_t drop = fabsf(normal.x) > fabsf(normal.y) ? (fabsf(normal.x) > fabsf(normal.z) ? 0 : 2) : (fabsf(normal.y) > fabsf(normal.z) ? 1 : 2);
    float facing = drop == 0 ? normal.x : drop == 1 ? normal.y : normal.z;
    uint32_t across = (drop + 1) % 3, up = (drop + 2) % 3;
    uint32_t *left = scratch;
    for (uint32_t at = 0; at < count; at++) left[at] = at;
    uint32_t remaining = count, made = 0, guard = 0;
    while (remaining > 3 && guard++ < count * count) {
        bool clipped = false;
        for (uint32_t at = 0; at < remaining && !clipped; at++) {
            uint32_t a = left[(at + remaining - 1) % remaining], b = left[at], c = left[(at + 1) % remaining];
            const float *pa = points + (size_t)corners[a] * 3, *pb = points + (size_t)corners[b] * 3, *pc = points + (size_t)corners[c] * 3;
            float cross = (pb[across] - pa[across]) * (pc[up] - pa[up]) - (pb[up] - pa[up]) * (pc[across] - pa[across]);
            if (cross * facing <= 0) continue;
            bool inside = false;
            for (uint32_t other = 0; other < remaining && !inside; other++) {
                uint32_t d = left[other];
                if (d == a || d == b || d == c) continue;
                const float *pd = points + (size_t)corners[d] * 3;
                float first = (pb[across] - pa[across]) * (pd[up] - pa[up]) - (pb[up] - pa[up]) * (pd[across] - pa[across]);
                float second = (pc[across] - pb[across]) * (pd[up] - pb[up]) - (pc[up] - pb[up]) * (pd[across] - pb[across]);
                float third = (pa[across] - pc[across]) * (pd[up] - pc[up]) - (pa[up] - pc[up]) * (pd[across] - pc[across]);
                inside = first * facing > 0 && second * facing > 0 && third * facing > 0;
            }
            if (inside) continue;
            out[made * 3] = a, out[made * 3 + 1] = b, out[made * 3 + 2] = c;
            made++;
            for (uint32_t move = at; move + 1 < remaining; move++) left[move] = left[move + 1];
            remaining--;
            clipped = true;
        }
        if (!clipped) break;
    }
    /* What is left, as a fan. */
    for (uint32_t at = 1; at + 1 < remaining; at++) {
        out[made * 3] = left[0], out[made * 3 + 1] = left[at], out[made * 3 + 2] = left[at + 1];
        made++;
    }
    return made;
}

/* What one corner of a polygon has: the vertex it becomes is one with the
 * same of all of it. */
enum { CORNER_FLOATS = 15 };

typedef struct corner_key {
    uint32_t control;
    float values[CORNER_FLOATS];
} corner_key;

static uint32_t key_hash(const corner_key *key, uint32_t floats)
{
    uint32_t hash = 2166136261u ^ key->control;
    hash *= 16777619u;
    for (uint32_t at = 0; at < floats; at++) {
        uint32_t bits;
        memcpy(&bits, &key->values[at], sizeof bits);
        hash = (hash ^ bits) * 16777619u;
    }
    return hash ^ hash >> 15;
}

/* The geometry's skin, and each control point's four strongest bones. */
typedef struct skin_weights {
    int32_t skin;
    uint16_t *joints;   /* four a control point */
    float *weights;
} skin_weights;

static void read_skin(fbx_reading *reading, const fbx_object *geometry, uint32_t control_count, list *skins, skin_weights *out)
{
    import_context *context = reading->context;
    out->skin = FX_IMPORT_NONE;
    out->joints = NULL;
    out->weights = NULL;
    uint32_t cursor = 0;
    const fbx_object *deformer = NULL;
    for (const fbx_object *held; (held = next_child(reading, geometry, "Deformer", &cursor, NULL)) != NULL;)
        if (is_subclass(held, "Skin")) {
            deformer = held;
            break;
        }
    if (deformer == NULL) return;
    if (((fbx_object *)deformer)->output >= 0) {
        out->skin = deformer->output;
    }
    list joints = { 0 }, binds = { 0 };
    out->joints = SCRATCH_ARRAY(context, uint16_t, (size_t)control_count * 4 + 4);
    out->weights = SCRATCH_ARRAY(context, float, (size_t)control_count * 4 + 4);
    memset(out->joints, 0, sizeof(uint16_t) * ((size_t)control_count * 4 + 4));
    memset(out->weights, 0, sizeof(float) * ((size_t)control_count * 4 + 4));
    uint32_t cluster_cursor = 0;
    bool many_bones = false;
    for (const fbx_object *cluster; (cluster = next_child(reading, deformer, "Deformer", &cluster_cursor, NULL)) != NULL;) {
        if (!is_subclass(cluster, "Cluster")) continue;
        uint32_t bone_cursor = 0;
        const fbx_object *bone = next_child(reading, cluster, "Model", &bone_cursor, NULL);
        if (bone == NULL || bone->output < 0) continue;
        if (joints.count > UINT16_MAX) {
            many_bones = true;
            break;
        }
        uint16_t joint = (uint16_t)joints.count;
        *LIST_PUSH(context->scratch, &joints, uint32_t) = (uint32_t)bone->output;
        /* The inverse bind: Transform, the mesh at bind time in the bone's space at bind time, which TransformLink,
         * the bone at bind time, takes to where the mesh then was. With no Transform, the mesh was at the origin. */
        mat4 bind = mat4_identity();
        uint32_t count = 0;
        const double *transform = fbx_doubles(context, fbx_value(cluster->node, "Transform"), &count);
        if (transform != NULL && count == 16) {
            for (uint32_t at = 0; at < 16; at++) bind.m[at] = (float)transform[at];
        } else {
            mat4 bone_bind = mat4_identity();
            const double *link = fbx_doubles(context, fbx_value(cluster->node, "TransformLink"), &count);
            if (link != NULL && count == 16)
                for (uint32_t at = 0; at < 16; at++) bone_bind.m[at] = (float)link[at];
            if (!mat4_invert(bone_bind, &bind)) bind = mat4_identity();
        }
        *LIST_PUSH(context->scratch, &binds, mat4) = converted(reading, bind);
        uint32_t index_count = 0, weight_count = 0;
        const int32_t *indices = fbx_ints(context, fbx_value(cluster->node, "Indexes"), &index_count);
        const double *weights = fbx_doubles(context, fbx_value(cluster->node, "Weights"), &weight_count);
        for (uint32_t at = 0; at < index_count && at < weight_count; at++) {
            if (indices[at] < 0 || (uint32_t)indices[at] >= control_count) continue;
            float weight = (float)weights[at];
            uint16_t *bones = out->joints + (size_t)indices[at] * 4;
            float *amounts = out->weights + (size_t)indices[at] * 4;
            /* Kept among the four strongest. */
            uint32_t weakest = 0;
            for (uint32_t slot = 1; slot < 4; slot++)
                if (amounts[slot] < amounts[weakest]) weakest = slot;
            if (weight > amounts[weakest]) {
                bones[weakest] = joint;
                amounts[weakest] = weight;
            }
        }
    }
    if (many_bones) import_note(context, "the skin of %s has more bones than a skin may", geometry->name);
    if (joints.count == 0) {
        out->joints = NULL;
        out->weights = NULL;
        return;
    }
    if (deformer->output < 0) {
        fx_import_skin *skin = LIST_PUSH(context->scratch, skins, fx_import_skin);
        memset(skin, 0, sizeof *skin);
        skin->name = arena_text(context->keep, deformer->name, strlen(deformer->name));
        skin->joint_count = joints.count;
        uint32_t *kept_joints = KEEP_ARRAY(context, uint32_t, joints.count);
        memcpy(kept_joints, joints.items, sizeof(uint32_t) * joints.count);
        skin->joints = kept_joints;
        float *kept_binds = KEEP_ARRAY(context, float, (size_t)joints.count * 16);
        for (uint32_t at = 0; at < joints.count; at++) memcpy(kept_binds + at * 16, LIST_AT(binds, mat4)[at].m, sizeof(float) * 16);
        skin->inverse_binds = kept_binds;
        ((fbx_object *)deformer)->output = (int32_t)(skins->count - 1);
    }
    out->skin = deformer->output;
}

/* A blend shape channel's last shape: what it moves at a full weight. */
typedef struct channel_shape {
    const fbx_object *channel;
    const int32_t *indices;
    const double *moves;
    uint32_t count;
} channel_shape;

static uint32_t read_channels(fbx_reading *reading, const fbx_object *geometry, channel_shape *out, uint32_t room)
{
    import_context *context = reading->context;
    uint32_t made = 0, cursor = 0;
    bool between = false, past = false;
    for (const fbx_object *deformer; (deformer = next_child(reading, geometry, "Deformer", &cursor, NULL)) != NULL;) {
        if (!is_subclass(deformer, "BlendShape")) continue;
        uint32_t channel_cursor = 0;
        for (const fbx_object *channel; (channel = next_child(reading, deformer, "Deformer", &channel_cursor, NULL)) != NULL;) {
            if (!is_subclass(channel, "BlendShapeChannel")) continue;
            const fbx_object *shape = NULL, *held;
            uint32_t shape_cursor = 0, shapes = 0;
            while ((held = next_child(reading, channel, "Geometry", &shape_cursor, NULL)) != NULL) {
                shape = held;
                shapes++;
            }
            if (shape == NULL) continue;
            if (shapes > 1) between = true;
            if (made >= room) {
                past = true;
                continue;
            }
            channel_shape *into = &out[made++];
            into->channel = channel;
            uint32_t index_count = 0, move_count = 0;
            into->indices = fbx_ints(context, fbx_value(shape->node, "Indexes"), &index_count);
            into->moves = fbx_doubles(context, fbx_value(shape->node, "Vertices"), &move_count);
            into->count = min_u32(index_count, move_count / 3);
        }
    }
    if (between) import_note(context, "the blend shapes of %s have shapes between their ends: only the last is read", geometry->name);
    if (past) import_note(context, "the mesh %s has more blend shapes than the %u a mesh may have", geometry->name, MAX_MORPHS);
    return made;
}

static void read_mesh(fbx_reading *reading, fbx_object *geometry, fx_import_mesh *out, list *skins)
{
    import_context *context = reading->context;
    const fbx_node *node = geometry->node;
    memset(out, 0, sizeof *out);
    out->name = arena_text(context->keep, geometry->name, strlen(geometry->name));

    /* The models that draw it: the first's geometric transform and materials are its. */
    uint32_t cursor = 0;
    const fbx_object *model = next_parent(reading, geometry, "Model", &cursor, NULL);
    mat4 geometric = mat4_identity();
    if (model != NULL) {
        vec3 zero = v3(0, 0, 0);
        geometric = mat4_mul(translation_matrix(vector_of(model, "GeometricTranslation", zero)),
                             mat4_mul(rotation_matrix(euler(vector_of(model, "GeometricRotation", zero), 0)),
                                      scale_matrix(vector_of(model, "GeometricScaling", v3(1, 1, 1)))));
        for (const fbx_object *other; (other = next_parent(reading, geometry, "Model", &cursor, NULL)) != NULL;) {
            vec3 place = vector_of(other, "GeometricTranslation", zero), turn = vector_of(other, "GeometricRotation", zero),
                 size = vector_of(other, "GeometricScaling", v3(1, 1, 1));
            vec3 first_place = vector_of(model, "GeometricTranslation", zero), first_turn = vector_of(model, "GeometricRotation", zero),
                 first_size = vector_of(model, "GeometricScaling", v3(1, 1, 1));
            if (memcmp(&place, &first_place, sizeof place) != 0 || memcmp(&turn, &first_turn, sizeof turn) != 0 || memcmp(&size, &first_size, sizeof size) != 0) {
                import_note(context, "the mesh %s is drawn with two geometric transforms: the first is taken", geometry->name);
                break;
            }
        }
    }
    mat4 places = mat4_mul(reading->axes, geometric);
    mat4 geometric_inverse;
    if (!mat4_invert(geometric, &geometric_inverse)) geometric_inverse = mat4_identity();
    /* Normals turn by the inverse transpose. */
    mat4 turns = mat4_identity();
    for (uint32_t column = 0; column < 3; column++)
        for (uint32_t row = 0; row < 3; row++) turns.m[column * 4 + row] = geometric_inverse.m[row * 4 + column];
    turns = mat4_mul(reading->axes, turns);

    uint32_t control_count = 0, corner_count = 0;
    const double *controls = fbx_doubles(context, fbx_value(node, "Vertices"), &control_count);
    const int32_t *polygon_corners = fbx_ints(context, fbx_value(node, "PolygonVertexIndex"), &corner_count);
    control_count /= 3;
    if (controls == NULL || polygon_corners == NULL) control_count = corner_count = 0;
    float *points = SCRATCH_ARRAY(context, float, (size_t)control_count * 3 + 3);
    for (uint32_t at = 0; at < control_count; at++) {
        vec3 place = mat4_point(places, v3((float)controls[at * 3], (float)controls[at * 3 + 1], (float)controls[at * 3 + 2]));
        v3_store(place, points + (size_t)at * 3);
    }

    layer normals = read_layer(reading, node, "LayerElementNormal", 0, "Normals", "NormalsIndex", 3);
    layer tangents = read_layer(reading, node, "LayerElementTangent", 0, "Tangents", "TangentsIndex", 3);
    layer binormals = read_layer(reading, node, "LayerElementBinormal", 0, "Binormals", "BinormalsIndex", 3);
    layer uv0 = read_layer(reading, node, "LayerElementUV", 0, "UV", "UVIndex", 2);
    layer uv1 = read_layer(reading, node, "LayerElementUV", 1, "UV", "UVIndex", 2);
    layer colors = read_layer(reading, node, "LayerElementColor", 0, "Colors", "ColorIndex", 4);
    bool has_tangents = normals.present && tangents.present && binormals.present;

    /* Each polygon's corners, its normal where the file gives none, its material. */
    uint32_t polygon_count = 0;
    for (uint32_t at = 0; at < corner_count; at++) polygon_count += polygon_corners[at] < 0;
    if (corner_count > 0 && polygon_corners[corner_count - 1] >= 0) polygon_count++;
    uint32_t *polygon_start = SCRATCH_ARRAY(context, uint32_t, polygon_count + 2);
    uint32_t *controls_of = SCRATCH_ARRAY(context, uint32_t, corner_count + 1);
    uint32_t polygon = 0, widest = 3;
    polygon_start[0] = 0;
    for (uint32_t at = 0; at < corner_count; at++) {
        int32_t given = polygon_corners[at];
        uint32_t control = given < 0 ? (uint32_t)~given : (uint32_t)given;
        if (control >= control_count) bad(reading);
        controls_of[at] = control;
        if (given < 0) {
            polygon_start[++polygon] = at + 1;
            widest = max_u32(widest, polygon_start[polygon] - polygon_start[polygon - 1]);
        }
    }
    if (polygon < polygon_count) {
        polygon_start[++polygon] = corner_count;
        widest = max_u32(widest, polygon_start[polygon] - polygon_start[polygon - 1]);
    }

    /* Smoothing where there are no normals: flat for each polygon, or round
     * a control point over the polygons its smoothing groups share. */
    float *flat = NULL, *smooth = NULL;
    const int32_t *smoothing = NULL;
    uint32_t smoothing_count = 0;
    int smoothing_mapping = MAPPING_ALL_SAME;
    if (!normals.present) {
        flat = SCRATCH_ARRAY(context, float, (size_t)polygon_count * 3 + 3);
        smooth = SCRATCH_ARRAY(context, float, (size_t)control_count * 3 + 3);
        memset(smooth, 0, sizeof(float) * ((size_t)control_count * 3 + 3));
        for (uint32_t index = 0; index < polygon_count; index++) {
            vec3 facing = v3(0, 0, 0);
            uint32_t first = polygon_start[index], count = polygon_start[index + 1] - first;
            for (uint32_t at = 0; at < count; at++) {
                vec3 here = v3_load(points + (size_t)controls_of[first + at] * 3), next = v3_load(points + (size_t)controls_of[first + (at + 1) % count] * 3);
                facing = v3_add(facing, v3((here.y - next.y) * (here.z + next.z), (here.z - next.z) * (here.x + next.x), (here.x - next.x) * (here.y + next.y)));
            }
            if (reading->mirrored) facing = v3_scale(facing, -1);
            v3_store(v3_norm_or(facing, v3(0, 1, 0)), flat + (size_t)index * 3);
            int32_t group = layer_integer(reading, node, "LayerElementSmoothing", "Smoothing", index, &smoothing, &smoothing_count, &smoothing_mapping);
            if (group > 0)
                for (uint32_t at = 0; at < count; at++) {
                    float *into = smooth + (size_t)controls_of[first + at] * 3;
                    into[0] += facing.x, into[1] += facing.y, into[2] += facing.z;
                }
        }
    }

    /* Every corner's attributes, and the vertex it is. */
    uint32_t floats = 3 + (has_tangents ? 4 : 0) + (uv0.present ? 2 : 0) + (uv1.present ? 2 : 0) + (colors.present ? 4 : 0);
    corner_key *keys = SCRATCH_ARRAY(context, corner_key, corner_count + 1);
    uint32_t table_size = 16;
    while (table_size < corner_count * 2) table_size *= 2;
    uint32_t *table = SCRATCH_ARRAY(context, uint32_t, table_size);
    memset(table, 0xFF, sizeof(uint32_t) * table_size);
    uint32_t *vertex_of = SCRATCH_ARRAY(context, uint32_t, corner_count + 1);
    uint32_t *first_corner = SCRATCH_ARRAY(context, uint32_t, corner_count + 1);
    uint32_t vertex_count = 0;
    for (uint32_t index = 0; index < polygon_count; index++) {
        for (uint32_t corner = polygon_start[index]; corner < polygon_start[index + 1]; corner++) {
            corner_key *key = &keys[corner];
            memset(key, 0, sizeof *key);
            uint32_t control = controls_of[corner];
            key->control = control;
            float *values = key->values;
            const double *normal = layer_value(&normals, corner, index, control);
            vec3 facing;
            if (normal != NULL) {
                facing = v3_norm_or(mat4_direction(turns, v3((float)normal[0], (float)normal[1], (float)normal[2])), v3(0, 1, 0));
            } else if (!normals.present) {
                int32_t group = layer_integer(reading, node, "LayerElementSmoothing", "Smoothing", index, &smoothing, &smoothing_count, &smoothing_mapping);
                facing = group > 0 ? v3_norm_or(v3_load(smooth + (size_t)control * 3), v3_load(flat + (size_t)index * 3)) : v3_load(flat + (size_t)index * 3);
            } else {
                facing = v3(0, 1, 0);
            }
            v3_store(facing, values);
            values += 3;
            if (has_tangents) {
                const double *tangent = layer_value(&tangents, corner, index, control), *binormal = layer_value(&binormals, corner, index, control);
                vec3 along = tangent != NULL ? v3_norm_or(mat4_direction(places, v3((float)tangent[0], (float)tangent[1], (float)tangent[2])), v3(1, 0, 0)) : v3(1, 0, 0);
                vec3 other = binormal != NULL ? mat4_direction(places, v3((float)binormal[0], (float)binormal[1], (float)binormal[2])) : v3_cross(facing, along);
                v3_store(along, values);
                values[3] = v3_dot(v3_cross(facing, along), other) < 0 ? -1.0f : 1.0f;
                values += 4;
            }
            if (uv0.present) {
                const double *held = layer_value(&uv0, corner, index, control);
                values[0] = held != NULL ? (float)held[0] : 0;
                /* FBX's pictures start at the bottom, glTF's at the top. */
                values[1] = held != NULL ? 1.0f - (float)held[1] : 0;
                values += 2;
            }
            if (uv1.present) {
                const double *held = layer_value(&uv1, corner, index, control);
                values[0] = held != NULL ? (float)held[0] : 0;
                values[1] = held != NULL ? 1.0f - (float)held[1] : 0;
                values += 2;
            }
            if (colors.present) {
                const double *held = layer_value(&colors, corner, index, control);
                /* As the screen shows them, as Blender reads them: made linear. */
                for (uint32_t channel = 0; channel < 3; channel++) values[channel] = held != NULL ? srgb_to_linear((float)held[channel]) : 1;
                values[3] = held != NULL ? (float)held[3] : 1;
            }
            uint32_t slot = key_hash(key, floats) & (table_size - 1);
            for (;;) {
                uint32_t held = table[slot];
                if (held == UINT32_MAX) {
                    table[slot] = vertex_count;
                    first_corner[vertex_count] = corner;
                    vertex_of[corner] = vertex_count++;
                    break;
                }
                const corner_key *other = &keys[first_corner[held]];
                if (other->control == key->control && memcmp(other->values, key->values, sizeof(float) * floats) == 0) {
                    vertex_of[corner] = held;
                    break;
                }
                slot = (slot + 1) & (table_size - 1);
            }
        }
    }

    /* The vertices. */
    skin_weights skin;
    read_skin(reading, geometry, control_count, skins, &skin);
    mesh_build mesh;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = vertex_count;
    mesh.positions = KEEP_ARRAY(context, float, (size_t)vertex_count * 3 + 3);
    mesh.normals = KEEP_ARRAY(context, float, (size_t)vertex_count * 3 + 3);
    mesh.tangents = KEEP_ARRAY(context, float, (size_t)vertex_count * 4 + 4);
    mesh.uv0 = KEEP_ZARRAY(context, float, (size_t)vertex_count * 2 + 2);
    mesh.uv1 = uv1.present ? KEEP_ARRAY(context, float, (size_t)vertex_count * 2 + 2) : NULL;
    mesh.colors = colors.present ? KEEP_ARRAY(context, float, (size_t)vertex_count * 4 + 4) : NULL;
    mesh.joints = skin.joints != NULL ? KEEP_ARRAY(context, uint16_t, (size_t)vertex_count * 4 + 4) : NULL;
    mesh.weights = skin.joints != NULL ? KEEP_ARRAY(context, float, (size_t)vertex_count * 4 + 4) : NULL;
    for (uint32_t vertex = 0; vertex < vertex_count; vertex++) {
        const corner_key *key = &keys[first_corner[vertex]];
        const float *values = key->values;
        memcpy(mesh.positions + (size_t)vertex * 3, points + (size_t)key->control * 3, sizeof(float) * 3);
        memcpy(mesh.normals + (size_t)vertex * 3, values, sizeof(float) * 3);
        values += 3;
        float *tangent = mesh.tangents + (size_t)vertex * 4;
        tangent[0] = 1, tangent[1] = 0, tangent[2] = 0, tangent[3] = 1;
        if (has_tangents) {
            memcpy(tangent, values, sizeof(float) * 4);
            values += 4;
        }
        if (uv0.present) {
            memcpy(mesh.uv0 + (size_t)vertex * 2, values, sizeof(float) * 2);
            values += 2;
        }
        if (uv1.present) {
            memcpy(mesh.uv1 + (size_t)vertex * 2, values, sizeof(float) * 2);
            values += 2;
        }
        if (colors.present) memcpy(mesh.colors + (size_t)vertex * 4, values, sizeof(float) * 4);
        if (mesh.joints != NULL) {
            memcpy(mesh.joints + (size_t)vertex * 4, skin.joints + (size_t)key->control * 4, sizeof(uint16_t) * 4);
            memcpy(mesh.weights + (size_t)vertex * 4, skin.weights + (size_t)key->control * 4, sizeof(float) * 4);
            normalize_weights(mesh.weights + (size_t)vertex * 4);
        }
    }

    /* The triangles, a run for each material its model names. */
    uint32_t material_list[256];
    uint32_t material_count = 0;
    if (model != NULL) {
        uint32_t material_cursor = 0;
        for (const fbx_object *material; (material = next_child(reading, model, "Material", &material_cursor, NULL)) != NULL;)
            if (material_count < 256) material_list[material_count++] = (uint32_t)material->output;
    }
    uint32_t triangle_room = 0;
    for (uint32_t index = 0; index < polygon_count; index++) {
        uint32_t count = polygon_start[index + 1] - polygon_start[index];
        if (count >= 3) triangle_room += count - 2;
    }
    uint32_t *triangles = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_room * 3 + 3);
    int32_t *triangle_material = SCRATCH_ARRAY(context, int32_t, triangle_room + 1);
    uint32_t *local = SCRATCH_ARRAY(context, uint32_t, (size_t)widest * 3), *clip = SCRATCH_ARRAY(context, uint32_t, widest);
    const int32_t *material_layer = NULL;
    uint32_t material_layer_count = 0;
    int material_mapping = MAPPING_ALL_SAME;
    uint32_t triangle_count = 0;
    bool past_materials = false;
    for (uint32_t index = 0; index < polygon_count; index++) {
        uint32_t first = polygon_start[index], count = polygon_start[index + 1] - first;
        if (count < 3) continue;
        uint32_t made = triangulate(points, controls_of + first, count, local, clip);
        int32_t slot = layer_integer(reading, node, "LayerElementMaterial", "Materials", index, &material_layer, &material_layer_count, &material_mapping);
        int32_t material = FX_IMPORT_NONE;
        if (slot >= 0 && (uint32_t)slot < material_count) material = (int32_t)material_list[slot];
        else if (slot < 0 && material_count > 0) material = (int32_t)material_list[0];
        else if (slot >= 0) past_materials = true;
        for (uint32_t at = 0; at < made; at++) {
            uint32_t a = vertex_of[first + local[at * 3]], b = vertex_of[first + local[at * 3 + 1]], c = vertex_of[first + local[at * 3 + 2]];
            uint32_t *into = triangles + (size_t)triangle_count * 3;
            into[0] = a;
            into[1] = reading->mirrored ? c : b;
            into[2] = reading->mirrored ? b : c;
            triangle_material[triangle_count++] = material;
        }
    }
    if (past_materials) import_note(context, "the mesh %s names a material its model has not", geometry->name);
    /* Runs in the order of the model's materials, then those with none. */
    mesh.indices = KEEP_ARRAY(context, uint32_t, (size_t)triangle_count * 3 + 3);
    list surfaces = { 0 };
    uint8_t *placed = SCRATCH_ARRAY(context, uint8_t, triangle_count + 1);
    memset(placed, 0, triangle_count + 1);
    for (uint32_t pass = 0; pass <= material_count; pass++) {
        int32_t wanted = pass < material_count ? (int32_t)material_list[pass] : FX_IMPORT_NONE;
        uint32_t first = mesh.index_count;
        for (uint32_t triangle = 0; triangle < triangle_count; triangle++) {
            if (placed[triangle] || triangle_material[triangle] != wanted) continue;
            placed[triangle] = 1;
            memcpy(mesh.indices + mesh.index_count, triangles + (size_t)triangle * 3, sizeof(uint32_t) * 3);
            mesh.index_count += 3;
        }
        if (mesh.index_count == first) continue;
        fx_import_surface *surface = LIST_PUSH(context->scratch, &surfaces, fx_import_surface);
        memset(surface, 0, sizeof *surface);
        surface->first_index = first;
        surface->index_count = mesh.index_count - first;
        surface->material = wanted;
    }
    if (!has_tangents) mesh_tangents(&mesh, 0, 0);
    if (surfaces.count == 0) {
        fx_import_surface *surface = LIST_PUSH(context->scratch, &surfaces, fx_import_surface);
        memset(surface, 0, sizeof *surface);
        surface->material = FX_IMPORT_NONE;
    }
    fx_import_surface *kept_surfaces = KEEP_ARRAY(context, fx_import_surface, surfaces.count);
    memcpy(kept_surfaces, surfaces.items, sizeof(fx_import_surface) * surfaces.count);

    /* The blend shapes, each the vertices it moves. */
    channel_shape channels[MAX_MORPHS];
    uint32_t channel_count = read_channels(reading, geometry, channels, MAX_MORPHS);
    if (channel_count > 0) {
        fx_import_morph *morphs = KEEP_ZARRAY(context, fx_import_morph, channel_count);
        float *moved = SCRATCH_ARRAY(context, float, (size_t)control_count * 3 + 3);
        uint8_t *moves = SCRATCH_ARRAY(context, uint8_t, control_count + 1);
        for (uint32_t index = 0; index < channel_count; index++) {
            const channel_shape *shape = &channels[index];
            memset(moves, 0, control_count + 1);
            for (uint32_t at = 0; at < shape->count; at++) {
                int32_t control = shape->indices[at];
                if (control < 0 || (uint32_t)control >= control_count) continue;
                vec3 delta = mat4_direction(places, v3((float)shape->moves[at * 3], (float)shape->moves[at * 3 + 1], (float)shape->moves[at * 3 + 2]));
                v3_store(delta, moved + (size_t)control * 3);
                moves[control] = 1;
            }
            uint32_t delta_count = 0;
            for (uint32_t vertex = 0; vertex < vertex_count; vertex++) delta_count += moves[keys[first_corner[vertex]].control];
            fx_import_morph_delta *deltas = KEEP_ZARRAY(context, fx_import_morph_delta, delta_count + 1);
            uint32_t written = 0;
            for (uint32_t vertex = 0; vertex < vertex_count; vertex++) {
                uint32_t control = keys[first_corner[vertex]].control;
                if (!moves[control]) continue;
                deltas[written].vertex = vertex;
                memcpy(deltas[written++].position, moved + (size_t)control * 3, sizeof(float) * 3);
            }
            const fbx_object *channel = shape->channel;
            morphs[index].name = arena_text(context->keep, channel->name, strlen(channel->name));
            morphs[index].weight = (float)number_of(channel, "DeformPercent", 0) / 100.0f;
            morphs[index].delta_count = written;
            morphs[index].deltas = deltas;
            ((fbx_object *)channel)->output = (int32_t)index;
        }
        out->morphs = morphs;
        out->morph_count = channel_count;
    }

    out->vertex_count = mesh.vertex_count;
    out->index_count = mesh.index_count;
    out->surface_count = surfaces.count;
    out->positions = mesh.positions;
    out->normals = mesh.normals;
    out->tangents = mesh.tangents;
    out->uv0 = mesh.uv0;
    out->uv1 = mesh.uv1;
    out->colors = mesh.colors;
    out->joints = mesh.joints;
    out->weights = mesh.weights;
    out->indices = mesh.indices;
    out->surfaces = kept_surfaces;

    /* Each model that draws it, with its skin. */
    cursor = 0;
    for (const fbx_object *user; (user = next_parent(reading, geometry, "Model", &cursor, NULL)) != NULL;) {
        if (user->output < 0) continue;
        fx_import_node *drawn = &LIST_AT(reading->nodes, fx_import_node)[user->output];
        drawn->mesh = geometry->output;
        drawn->skin = skin.skin;
    }
}

static void read_meshes(fbx_reading *reading)
{
    import_context *context = reading->context;
    uint32_t count = 0;
    for (uint32_t at = 0; at < reading->object_count; at++) {
        fbx_object *object = &reading->objects[at];
        if (!is_kind(object, "Geometry")) continue;
        if (is_subclass(object, "Mesh")) {
            object->output = (int32_t)count++;
        } else if (!is_subclass(object, "Shape")) {
            import_note(context, "the geometry %s is a %s, which is not read", object->name, object->subclass);
        }
    }
    fx_import_mesh *made = KEEP_ARRAY(context, fx_import_mesh, count + 1);
    list skins = { 0 };
    for (uint32_t at = 0; at < reading->object_count; at++) {
        fbx_object *object = &reading->objects[at];
        if (is_kind(object, "Geometry") && is_subclass(object, "Mesh")) read_mesh(reading, object, &made[object->output], &skins);
    }
    /* A channel's morph belongs to its mesh. */
    for (uint32_t at = 0; at < reading->object_count; at++) {
        fbx_object *geometry = &reading->objects[at];
        if (!is_kind(geometry, "Geometry") || !is_subclass(geometry, "Mesh")) continue;
        uint32_t cursor = 0;
        for (const fbx_object *deformer; (deformer = next_child(reading, geometry, "Deformer", &cursor, NULL)) != NULL;) {
            uint32_t channel_cursor = 0;
            for (const fbx_object *channel; (channel = next_child(reading, deformer, "Deformer", &channel_cursor, NULL)) != NULL;)
                if (is_subclass(channel, "BlendShapeChannel")) ((fbx_object *)channel)->owner = geometry->output;
        }
    }
    reading->scene->meshes = made;
    reading->scene->mesh_count = count;
    fx_import_skin *kept = KEEP_ARRAY(context, fx_import_skin, skins.count + 1);
    if (skins.count > 0) memcpy(kept, skins.items, sizeof(fx_import_skin) * skins.count);
    reading->scene->skins = kept;
    reading->scene->skin_count = skins.count;
}

/* ------------------------------------------------------------ animation */

typedef struct curve {
    const int64_t *times;
    const float *values;
    uint32_t count;
    const int32_t *flags;         /* each key's, from the shared attributes */
    const float *data;            /* four a key: right slope, next left slope... */
    bool present;
    float fallback;
} curve;

static curve read_curve(fbx_reading *reading, const fbx_object *object, float fallback)
{
    import_context *context = reading->context;
    curve out;
    memset(&out, 0, sizeof out);
    out.fallback = fallback;
    if (object == NULL) return out;
    uint32_t time_count = 0, value_count = 0, flag_count = 0, data_count = 0, reference_count = 0;
    out.times = fbx_longs(context, fbx_value(object->node, "KeyTime"), &time_count);
    out.values = fbx_floats(context, fbx_value(object->node, "KeyValueFloat"), &value_count);
    out.count = min_u32(time_count, value_count);
    out.present = out.count > 0;
    const int32_t *flags = fbx_ints(context, fbx_value(object->node, "KeyAttrFlags"), &flag_count);
    const float *data = fbx_floats(context, fbx_value(object->node, "KeyAttrDataFloat"), &data_count);
    const int32_t *references = fbx_ints(context, fbx_value(object->node, "KeyAttrRefCount"), &reference_count);
    if (out.count == 0) return out;
    /* Each attribute holds for as many keys as its count says. */
    int32_t *key_flags = SCRATCH_ARRAY(context, int32_t, out.count);
    float *key_data = SCRATCH_ARRAY(context, float, (size_t)out.count * 4);
    uint32_t key = 0;
    for (uint32_t attribute = 0; attribute < flag_count && key < out.count; attribute++) {
        uint32_t run = attribute < reference_count && references[attribute] > 0 ? (uint32_t)references[attribute] : 1;
        for (uint32_t at = 0; at < run && key < out.count; at++, key++) {
            key_flags[key] = flags[attribute];
            for (uint32_t part = 0; part < 4; part++) key_data[key * 4 + part] = attribute * 4 + part < data_count ? data[attribute * 4 + part] : 0;
        }
    }
    for (; key < out.count; key++) {
        key_flags[key] = KEY_LINEAR;
        memset(key_data + key * 4, 0, sizeof(float) * 4);
    }
    out.flags = key_flags;
    out.data = key_data;
    return out;
}

/* The curve's value at `time`, in ticks, as FBX interpolates it. */
static float curve_at(const curve *held, int64_t time)
{
    if (!held->present) return held->fallback;
    if (time <= held->times[0]) return held->values[0];
    if (time >= held->times[held->count - 1]) return held->values[held->count - 1];
    uint32_t low = 0, high = held->count - 1;
    while (high - low > 1) {
        uint32_t middle = (low + high) / 2;
        if (held->times[middle] <= time) low = middle;
        else high = middle;
    }
    double span = (double)(held->times[high] - held->times[low]);
    float share = span > 0 ? (float)((double)(time - held->times[low]) / span) : 0;
    float from = held->values[low], to = held->values[high];
    int32_t flags = held->flags[low];
    if (flags & KEY_CONSTANT) return (flags & KEY_CONSTANT_NEXT) ? to : from;
    if (flags & KEY_CUBIC) {
        float seconds = (float)(span / TICKS_PER_SECOND);
        float out_slope = held->data[low * 4] * seconds, in_slope = held->data[low * 4 + 1] * seconds;
        float share2 = share * share, share3 = share2 * share;
        return (2 * share3 - 3 * share2 + 1) * from + (share3 - 2 * share2 + share) * out_slope + (-2 * share3 + 3 * share2) * to + (share3 - share2) * in_slope;
    }
    return from + (to - from) * share;
}

/* A curve node's three curves - or one, for a weight - with its defaults. */
typedef struct curve_node {
    curve axes[3];
} curve_node;

static curve_node read_curve_node(fbx_reading *reading, const fbx_object *object, vec3 fallback)
{
    curve_node out;
    static const char *const names[3] = { "d|X", "d|Y", "d|Z" };
    const float defaults[3] = { fallback.x, fallback.y, fallback.z };
    for (uint32_t axis = 0; axis < 3; axis++) {
        float value = (float)number_of(object, names[axis], defaults[axis]);
        out.axes[axis] = read_curve(reading, NULL, value);
    }
    uint32_t cursor = 0;
    const char *property = NULL;
    for (const fbx_object *held; (held = next_child(reading, object, "AnimationCurve", &cursor, &property)) != NULL;) {
        for (uint32_t axis = 0; axis < 3; axis++)
            if (property != NULL && strcmp(property, names[axis]) == 0) out.axes[axis] = read_curve(reading, held, out.axes[axis].fallback);
        if (property != NULL && strcmp(property, "d|DeformPercent") == 0) out.axes[0] = read_curve(reading, held, out.axes[0].fallback);
    }
    return out;
}

static void curve_span(const curve_node *node, int64_t *first, int64_t *last)
{
    for (uint32_t axis = 0; axis < 3; axis++) {
        const curve *held = &node->axes[axis];
        if (!held->present) continue;
        if (held->times[0] < *first) *first = held->times[0];
        if (held->times[held->count - 1] > *last) *last = held->times[held->count - 1];
    }
}

static vec3 curve_node_at(const curve_node *node, int64_t time)
{
    return v3(curve_at(&node->axes[0], time), curve_at(&node->axes[1], time), curve_at(&node->axes[2], time));
}

/* One model's curves in a layer. */
typedef struct animated_model {
    const fbx_object *model;
    curve_node parts[3];          /* translation, rotation, scaling */
    bool has[3];
} animated_model;

typedef struct animated_weight {
    const fbx_object *channel;
    curve_node weight;
} animated_weight;

static void read_animations(fbx_reading *reading)
{
    import_context *context = reading->context;
    list animations = { 0 };
    for (uint32_t at = 0; at < reading->object_count; at++) {
        const fbx_object *stack = &reading->objects[at];
        if (!is_kind(stack, "AnimationStack")) continue;
        uint32_t cursor = 0;
        const fbx_object *layer_object = next_child(reading, stack, "AnimationLayer", &cursor, NULL);
        if (layer_object == NULL) continue;
        if (next_child(reading, stack, "AnimationLayer", &cursor, NULL) != NULL)
            import_note(context, "the animation %s has more than one layer: only the first is read", stack->name);
        list models = { 0 }, weights = { 0 };
        int64_t first = INT64_MAX, last = INT64_MIN;
        uint32_t node_cursor = 0;
        for (const fbx_object *curves; (curves = next_child(reading, layer_object, "AnimationCurveNode", &node_cursor, NULL)) != NULL;) {
            uint32_t target_cursor = 0;
            const char *property = NULL;
            for (const fbx_object *target; (target = next_parent(reading, curves, NULL, &target_cursor, &property)) != NULL;) {
                if (property == NULL) continue;
                if (is_kind(target, "Model") && target->output >= 0) {
                    uint32_t part = strcmp(property, "Lcl Translation") == 0 ? 0 : strcmp(property, "Lcl Rotation") == 0 ? 1 : strcmp(property, "Lcl Scaling") == 0 ? 2 : 3;
                    if (part == 3) continue;
                    animated_model *held = NULL;
                    for (uint32_t index = 0; index < models.count && held == NULL; index++)
                        if (LIST_AT(models, animated_model)[index].model == target) held = &LIST_AT(models, animated_model)[index];
                    if (held == NULL) {
                        held = LIST_PUSH(context->scratch, &models, animated_model);
                        memset(held, 0, sizeof *held);
                        held->model = target;
                    }
                    static const char *const statics[3] = { "Lcl Translation", "Lcl Rotation", "Lcl Scaling" };
                    vec3 rest = vector_of(target, statics[part], part == 2 ? v3(1, 1, 1) : v3(0, 0, 0));
                    held->parts[part] = read_curve_node(reading, curves, rest);
                    held->has[part] = true;
                    curve_span(&held->parts[part], &first, &last);
                } else if (is_kind(target, "Deformer") && is_subclass(target, "BlendShapeChannel") && strcmp(property, "DeformPercent") == 0) {
                    animated_weight *held = LIST_PUSH(context->scratch, &weights, animated_weight);
                    held->channel = target;
                    float rest = (float)number_of(target, "DeformPercent", 0);
                    held->weight = read_curve_node(reading, curves, v3(rest, rest, rest));
                    curve_span(&held->weight, &first, &last);
                }
            }
        }
        if (models.count == 0 && weights.count == 0) continue;
        /* The stack's own span where it gives one, else its keys'. */
        int64_t start = fbx_integer(fbx_property_at(property_of(stack, "LocalStart"), 4), 0);
        int64_t stop = fbx_integer(fbx_property_at(property_of(stack, "LocalStop"), 4), 0);
        if (stop <= start) {
            start = first <= last ? first : 0;
            stop = first <= last ? last : 0;
        }
        double seconds = (double)(stop - start) / TICKS_PER_SECOND;
        double frames_exact = seconds * reading->frame_rate;
        uint32_t frames = (uint32_t)(frames_exact + 0.5) + 1;
        if (frames > MAX_FRAMES) {
            import_note(context, "the animation %s is longer than %u frames: it is cut short", stack->name, MAX_FRAMES);
            frames = MAX_FRAMES;
        }
        float *times = KEEP_ARRAY(context, float, frames);
        for (uint32_t frame = 0; frame < frames; frame++) times[frame] = (float)(frame / reading->frame_rate);
        list channels = { 0 };
        for (uint32_t index = 0; index < models.count; index++) {
            const animated_model *held = &LIST_AT(models, animated_model)[index];
            float *translations = KEEP_ARRAY(context, float, (size_t)frames * 3);
            float *rotations = KEEP_ARRAY(context, float, (size_t)frames * 4);
            float *scales = KEEP_ARRAY(context, float, (size_t)frames * 3);
            vec3 rest[3] = { vector_of(held->model, "Lcl Translation", v3(0, 0, 0)), vector_of(held->model, "Lcl Rotation", v3(0, 0, 0)),
                             vector_of(held->model, "Lcl Scaling", v3(1, 1, 1)) };
            for (uint32_t frame = 0; frame < frames; frame++) {
                int64_t time = start + (int64_t)((double)frame / reading->frame_rate * TICKS_PER_SECOND + 0.5);
                vec3 parts[3];
                for (uint32_t part = 0; part < 3; part++) parts[part] = held->has[part] ? curve_node_at(&held->parts[part], time) : rest[part];
                store_trs(converted(reading, model_matrix(held->model, parts[0], parts[1], parts[2])), translations + frame * 3, rotations + frame * 4,
                          scales + frame * 3);
                /* The shorter way round from the frame before. */
                if (frame > 0) {
                    float *now = rotations + frame * 4, *before = now - 4;
                    if (now[0] * before[0] + now[1] * before[1] + now[2] * before[2] + now[3] * before[3] < 0)
                        for (uint32_t part = 0; part < 4; part++) now[part] = -now[part];
                }
            }
            uint32_t node = (uint32_t)held->model->output;
            *LIST_PUSH(context->scratch, &channels, fx_import_channel) = (fx_import_channel){ node, FX_IMPORT_PATH_TRANSLATION, FX_IMPORT_LINEAR, 0, frames, 3, times, translations };
            *LIST_PUSH(context->scratch, &channels, fx_import_channel) = (fx_import_channel){ node, FX_IMPORT_PATH_ROTATION, FX_IMPORT_LINEAR, 0, frames, 4, times, rotations };
            *LIST_PUSH(context->scratch, &channels, fx_import_channel) = (fx_import_channel){ node, FX_IMPORT_PATH_SCALE, FX_IMPORT_LINEAR, 0, frames, 3, times, scales };
        }
        for (uint32_t index = 0; index < weights.count; index++) {
            const animated_weight *held = &LIST_AT(weights, animated_weight)[index];
            if (held->channel->owner < 0 || held->channel->output < 0) continue;
            float *values = KEEP_ARRAY(context, float, frames);
            for (uint32_t frame = 0; frame < frames; frame++) {
                int64_t time = start + (int64_t)((double)frame / reading->frame_rate * TICKS_PER_SECOND + 0.5);
                values[frame] = curve_at(&held->weight.axes[0], time) / 100.0f;
            }
            const fx_import_node *nodes = LIST_AT(reading->nodes, fx_import_node);
            for (uint32_t node = 0; node < reading->nodes.count; node++)
                if (nodes[node].mesh == held->channel->owner)
                    *LIST_PUSH(context->scratch, &channels, fx_import_channel) =
                        (fx_import_channel){ node, FX_IMPORT_PATH_WEIGHTS, FX_IMPORT_LINEAR, (uint32_t)held->channel->output, frames, 1, times, values };
        }
        fx_import_animation *animation = LIST_PUSH(context->scratch, &animations, fx_import_animation);
        animation->name = arena_text(context->keep, stack->name, strlen(stack->name));
        animation->duration = times[frames - 1];
        animation->channel_count = channels.count;
        fx_import_channel *kept = KEEP_ARRAY(context, fx_import_channel, channels.count + 1);
        if (channels.count > 0) memcpy(kept, channels.items, sizeof(fx_import_channel) * channels.count);
        animation->channels = kept;
    }
    fx_import_animation *kept = KEEP_ARRAY(context, fx_import_animation, animations.count + 1);
    if (animations.count > 0) memcpy(kept, animations.items, sizeof(fx_import_animation) * animations.count);
    reading->scene->animations = kept;
    reading->scene->animation_count = animations.count;
}

/* ------------------------------------------------------------------ read */

void fbx_read(import_context *context, const uint8_t *bytes, size_t size)
{
    fbx_reading reading;
    memset(&reading, 0, sizeof reading);
    reading.context = context;
    reading.scene = &context->scene->scene;
    reading.bytes = bytes;
    reading.size = size;
    uint32_t version = 0;
    reading.root = fbx_parse(context, bytes, size, &version);
    reading.globals = fbx_child(fbx_child(reading.root, "GlobalSettings"), "Properties70");
    index_objects(&reading);
    index_links(&reading);
    read_axes(&reading);
    reading.frame_rate = frame_rate_of(&reading);
    float unit = (float)global_number(&reading, "UnitScaleFactor", 1) * CENTIMETRE;
    if (!(unit > 0) || !isfinite(unit)) unit = CENTIMETRE;
    reading.scene->unit_in_metres = unit;

    read_models(&reading);
    read_materials(&reading);
    read_meshes(&reading);
    read_attributes(&reading);
    read_animations(&reading);

    fx_import_scene *scene = reading.scene;
    fx_import_image *images = KEEP_ARRAY(context, fx_import_image, reading.images.count + 1);
    if (reading.images.count > 0) memcpy(images, reading.images.items, sizeof(fx_import_image) * reading.images.count);
    scene->images = images;
    scene->image_count = reading.images.count;

    /* The nodes, with their children and the roots. */
    uint32_t node_count = reading.nodes.count;
    fx_import_node *nodes = KEEP_ARRAY(context, fx_import_node, node_count + 1);
    if (node_count > 0) memcpy(nodes, reading.nodes.items, sizeof(fx_import_node) * node_count);
    uint32_t *child_counts = SCRATCH_ARRAY(context, uint32_t, node_count + 1);
    memset(child_counts, 0, sizeof(uint32_t) * (node_count + 1));
    uint32_t root_count = 0;
    for (uint32_t node = 0; node < node_count; node++) {
        if (nodes[node].parent >= 0) child_counts[nodes[node].parent]++;
        else root_count++;
    }
    uint32_t *roots = KEEP_ARRAY(context, uint32_t, root_count + 1);
    root_count = 0;
    for (uint32_t node = 0; node < node_count; node++) {
        nodes[node].children = KEEP_ARRAY(context, uint32_t, child_counts[node] + 1);
        nodes[node].child_count = 0;
    }
    for (uint32_t node = 0; node < node_count; node++) {
        int32_t parent = nodes[node].parent;
        if (parent >= 0) ((uint32_t *)nodes[parent].children)[nodes[parent].child_count++] = node;
        else roots[root_count++] = node;
    }
    scene->nodes = nodes;
    scene->node_count = node_count;
    scene->roots = roots;
    scene->root_count = root_count;
    float factor = unit * context->scene->options.scale;
    if (factor != 1.0f) scene_rescale(context, factor);
}
