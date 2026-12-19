/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* What a toon look needs of a mesh, made once at import:
 * - outline normals: each vertex's normal averaged with those of every
 *   vertex at its place, so an inverted hull does not split where the mesh
 *   is cut for its pictures or a hard edge;
 * - which surfaces are the face's skin, the face's details, hair or body,
 *   by their materials' names as VRoid and most avatar tools give them;
 * - the head's ellipsoid, fitted to the face's skin at rest, and the face's
 *   normals made round it, so light falls on a face as on a drawn one. */

#include <ctype.h>
#include <float.h>

#include "import_internal.h"

/* A face of fewer vertices than this fits no ellipsoid. */
#define LEAST_FACE_VERTICES 12u
/* A fitted radius further than this from the face's box's is not taken. */
#define MOST_FIT_RATIO 2.0f

/* ------------------------------------------------------------ outlines */

static uint32_t place_hash(const float *place)
{
    uint32_t hash = 2166136261u;
    for (uint32_t axis = 0; axis < 3; axis++) {
        /* +0 and -0 are one place. */
        float value = place[axis] == 0 ? 0 : place[axis];
        uint32_t bits;
        memcpy(&bits, &value, sizeof bits);
        hash = (hash ^ bits) * 16777619u;
    }
    return hash ^ hash >> 16;
}

static void outline_normals(import_context *context, fx_import_mesh *mesh)
{
    uint32_t count = mesh->vertex_count;
    float *made = KEEP_ARRAY(context, float, (size_t)count * 3 + 3);
    uint32_t size = 16;
    while (size < count * 2) size *= 2;
    uint32_t *table = SCRATCH_ARRAY(context, uint32_t, size);
    memset(table, 0xFF, sizeof(uint32_t) * size);
    /* Each vertex's first vertex at its place, which sums them. */
    uint32_t *first_at = SCRATCH_ARRAY(context, uint32_t, count + 1);
    float *sums = SCRATCH_ARRAY(context, float, (size_t)count * 3 + 3);
    memset(sums, 0, sizeof(float) * ((size_t)count * 3 + 3));
    for (uint32_t vertex = 0; vertex < count; vertex++) {
        const float *place = mesh->positions + (size_t)vertex * 3;
        uint32_t slot = place_hash(place) & (size - 1);
        for (;;) {
            uint32_t held = table[slot];
            if (held == UINT32_MAX) {
                table[slot] = vertex;
                first_at[vertex] = vertex;
                break;
            }
            if (memcmp(mesh->positions + (size_t)held * 3, place, sizeof(float) * 3) == 0) {
                first_at[vertex] = held;
                break;
            }
            slot = (slot + 1) & (size - 1);
        }
        float *sum = sums + (size_t)first_at[vertex] * 3;
        const float *normal = mesh->normals + (size_t)vertex * 3;
        sum[0] += normal[0], sum[1] += normal[1], sum[2] += normal[2];
    }
    for (uint32_t vertex = 0; vertex < count; vertex++) {
        vec3 own = v3_load(mesh->normals + (size_t)vertex * 3);
        v3_store(v3_norm_or(v3_load(sums + (size_t)first_at[vertex] * 3), own), made + (size_t)vertex * 3);
    }
    mesh->outline_normals = made;
}

/* ---------------------------------------------------------------- parts */

static bool has_word(const char *name, const char *word)
{
    size_t length = strlen(word);
    for (const char *at = name; *at != 0; at++) {
        size_t matched = 0;
        while (matched < length && at[matched] != 0 && tolower((unsigned char)at[matched]) == word[matched]) matched++;
        if (matched == length) return true;
    }
    return false;
}

/* A material's part by its name: VRoid's "N00_000_00_Face_00_SKIN",
 * "..._FaceEyelash_00_FACE", "..._HairBack_00_HAIR", and the words most
 * tools use. */
static uint32_t part_named(const char *name)
{
    static const char *const details[] = { "eye", "iris", "pupil", "brow", "lash", "mouth", "teeth", "tooth", "tongue", "highlight", "matuge", "mayu" };
    static const char *const hairs[] = { "hair", "bang", "ahoge", "kami", "ponytail", "twintail" };
    if (name == NULL || name[0] == 0) return FX_IMPORT_TOON_PART_NONE;
    for (size_t at = 0; at < sizeof details / sizeof details[0]; at++)
        if (has_word(name, details[at])) return FX_IMPORT_TOON_PART_FACE_DETAIL;
    if (has_word(name, "face") || has_word(name, "kao") || has_word(name, "head_skin")) {
        /* VRoid's face materials but its skin say _FACE or _EYE at the end. */
        return has_word(name, "_face") && !has_word(name, "skin") ? FX_IMPORT_TOON_PART_FACE_DETAIL : FX_IMPORT_TOON_PART_FACE;
    }
    for (size_t at = 0; at < sizeof hairs / sizeof hairs[0]; at++)
        if (has_word(name, hairs[at])) return FX_IMPORT_TOON_PART_HAIR;
    return FX_IMPORT_TOON_PART_BODY;
}

void toon_mesh(import_context *context, uint32_t mesh_index)
{
    import_scene *held = context->scene;
    fx_import_mesh *mesh = &SCENE_MESHES(held)[mesh_index];
    if (mesh->vertex_count == 0) return;
    outline_normals(context, mesh);
    fx_import_surface *surfaces = (fx_import_surface *)mesh->surfaces;
    for (uint32_t at = 0; at < mesh->surface_count; at++) {
        int32_t material = surfaces[at].material;
        const char *name = material >= 0 && (uint32_t)material < held->scene.material_count ? held->scene.materials[material].name : NULL;
        uint32_t part = part_named(name);
        /* Only an avatar's body is known for one: anything else unnamed is no part. */
        if (part == FX_IMPORT_TOON_PART_BODY && held->scene.avatar == NULL && (name == NULL || name[0] == 0)) part = FX_IMPORT_TOON_PART_NONE;
        surfaces[at].toon_part = part;
    }
}

/* ----------------------------------------------------------------- head */

static mat4 node_local(const fx_import_node *node)
{
    quat turn = { node->rotation[0], node->rotation[1], node->rotation[2], node->rotation[3] };
    return mat4_from_trs(v3_load(node->translation), turn, v3_load(node->scale));
}

/* Each node's place in the scene at rest. */
static mat4 *world_places(import_context *context, const fx_import_scene *scene)
{
    mat4 *places = SCRATCH_ARRAY(context, mat4, scene->node_count + 1);
    uint8_t *done = SCRATCH_ARRAY(context, uint8_t, scene->node_count + 1);
    memset(done, 0, scene->node_count + 1);
    uint32_t *path = SCRATCH_ARRAY(context, uint32_t, scene->node_count + 1);
    for (uint32_t node = 0; node < scene->node_count; node++) {
        uint32_t depth = 0;
        int32_t up = (int32_t)node;
        while (up >= 0 && !done[up] && depth <= scene->node_count) {
            path[depth++] = (uint32_t)up;
            up = scene->nodes[up].parent;
        }
        for (uint32_t at = depth; at > 0; at--) {
            uint32_t here = path[at - 1];
            int32_t parent = scene->nodes[here].parent;
            places[here] = parent >= 0 && done[parent] ? mat4_mul(places[parent], node_local(&scene->nodes[here])) : node_local(&scene->nodes[here]);
            done[here] = 1;
        }
    }
    return places;
}

/* What takes a vertex of the mesh `node` draws into the scene at rest:
 * its skin's blend of bones, or the node's place. */
typedef struct vertex_places {
    const fx_import_mesh *mesh;
    const fx_import_skin *skin;
    mat4 node_place;
    mat4 *bone_places;            /* a joint's place times its inverse bind */
} vertex_places;

static vertex_places places_of(import_context *context, const fx_import_scene *scene, const mat4 *world, uint32_t node)
{
    vertex_places out;
    memset(&out, 0, sizeof out);
    const fx_import_node *drawn = &scene->nodes[node];
    out.mesh = &scene->meshes[drawn->mesh];
    out.node_place = world[node];
    if (drawn->skin >= 0 && out.mesh->joints != NULL) {
        out.skin = &scene->skins[drawn->skin];
        out.bone_places = SCRATCH_ARRAY(context, mat4, out.skin->joint_count + 1);
        for (uint32_t joint = 0; joint < out.skin->joint_count; joint++) {
            mat4 bind;
            memcpy(bind.m, out.skin->inverse_binds + (size_t)joint * 16, sizeof bind.m);
            out.bone_places[joint] = mat4_mul(world[out.skin->joints[joint]], bind);
        }
    }
    return out;
}

static mat4 vertex_matrix(const vertex_places *places, uint32_t vertex)
{
    if (places->skin == NULL) return places->node_place;
    mat4 blend;
    memset(&blend, 0, sizeof blend);
    const uint16_t *joints = places->mesh->joints + (size_t)vertex * 4;
    const float *weights = places->mesh->weights + (size_t)vertex * 4;
    for (uint32_t slot = 0; slot < 4; slot++) {
        if (weights[slot] <= 0 || joints[slot] >= places->skin->joint_count) continue;
        const float *bone = places->bone_places[joints[slot]].m;
        for (uint32_t at = 0; at < 16; at++) blend.m[at] += bone[at] * weights[slot];
    }
    return blend;
}

static bool is_face(const fx_import_mesh *mesh, uint32_t surface) { return mesh->surfaces[surface].toon_part == FX_IMPORT_TOON_PART_FACE; }

/* Solves the 6 by 6 system in place by elimination with pivots; false
 * where it has no one answer. */
static bool solve6(double system[6][7])
{
    for (uint32_t column = 0; column < 6; column++) {
        uint32_t pivot = column;
        for (uint32_t row = column + 1; row < 6; row++)
            if (fabs(system[row][column]) > fabs(system[pivot][column])) pivot = row;
        if (fabs(system[pivot][column]) < 1e-18) return false;
        if (pivot != column)
            for (uint32_t at = 0; at < 7; at++) {
                double swap = system[column][at];
                system[column][at] = system[pivot][at];
                system[pivot][at] = swap;
            }
        for (uint32_t row = 0; row < 6; row++) {
            if (row == column) continue;
            double factor = system[row][column] / system[column][column];
            for (uint32_t at = column; at < 7; at++) system[row][at] -= factor * system[column][at];
        }
    }
    for (uint32_t row = 0; row < 6; row++) system[row][6] /= system[row][row];
    return true;
}

/* The ellipsoid, its axes along the frame's, nearest the points: A x^2 +
 * B y^2 + C z^2 + D x + E y + F z = 1 by least squares, where that gives
 * one near the box's; the box's own where not. The face's front is +z. */
static void fit_ellipsoid(const vec3 *points, uint32_t count, vec3 *center, vec3 *radii)
{
    vec3 low = v3(FLT_MAX, FLT_MAX, FLT_MAX), high = v3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (uint32_t at = 0; at < count; at++) low = v3_min(low, points[at]), high = v3_max(high, points[at]);
    /* From the box: as wide and as tall as the face, as deep as it is wide
     * - a face is the front of a head - or as the skin is, where it goes
     * further round; its front the face's front. */
    vec3 box_radii = v3((high.x - low.x) * 0.5f, (high.y - low.y) * 0.5f, 0);
    box_radii.z = maxf(box_radii.x, (high.z - low.z) * 0.5f);
    vec3 box_center = v3((high.x + low.x) * 0.5f, (high.y + low.y) * 0.5f, high.z - box_radii.z);
    *center = box_center;
    *radii = box_radii;
    /* Fitted about the box's centre, scaled to it, so the numbers stay near one. */
    float scale = maxf(box_radii.x, maxf(box_radii.y, box_radii.z));
    if (!(scale > 0)) return;
    double system[6][7];
    memset(system, 0, sizeof system);
    for (uint32_t at = 0; at < count; at++) {
        vec3 point = v3_scale(v3_sub(points[at], box_center), 1 / scale);
        double terms[6] = { point.x * point.x, point.y * point.y, point.z * point.z, point.x, point.y, point.z };
        for (uint32_t row = 0; row < 6; row++) {
            for (uint32_t column = 0; column < 6; column++) system[row][column] += terms[row] * terms[column];
            system[row][6] += terms[row];
        }
    }
    if (!solve6(system)) return;
    double a = system[0][6], b = system[1][6], c = system[2][6], d = system[3][6], e = system[4][6], f = system[5][6];
    if (!(a > 0 && b > 0 && c > 0)) return;
    double cx = -d / (2 * a), cy = -e / (2 * b), cz = -f / (2 * c);
    double right = 1 + a * cx * cx + b * cy * cy + c * cz * cz;
    if (!(right > 0)) return;
    vec3 fitted_radii = v3((float)sqrt(right / a) * scale, (float)sqrt(right / b) * scale, (float)sqrt(right / c) * scale);
    vec3 fitted_center = v3_add(box_center, v3((float)cx * scale, (float)cy * scale, (float)cz * scale));
    for (uint32_t axis = 0; axis < 3; axis++) {
        float fitted = (&fitted_radii.x)[axis], boxed = maxf((&box_radii.x)[axis], 1e-6f);
        if (!(fitted < boxed * MOST_FIT_RATIO && fitted > boxed / MOST_FIT_RATIO)) return;
    }
    *center = fitted_center;
    *radii = fitted_radii;
}

void toon_finish(import_context *context)
{
    import_scene *held = context->scene;
    fx_import_scene *scene = &held->scene;
    fx_import_avatar *avatar = held->avatar;
    if (avatar == NULL || avatar->human_bones[FX_HUMAN_HEAD] < 0) return;
    mat4 *world = world_places(context, scene);
    /* The frame the face is fitted in: the scene's up, the avatar's front. */
    vec3 front = v3_norm_or(v3_load(avatar->front), v3(0, 0, 1));
    float yaw = atan2f(front.x, front.z);
    quat facing = { 0, sinf(yaw * 0.5f), 0, cosf(yaw * 0.5f) };
    quat into_frame = { -facing.x, -facing.y, -facing.z, facing.w };

    /* The face's skin at rest, in that frame. */
    list points = { 0 };
    for (uint32_t node = 0; node < scene->node_count; node++) {
        const fx_import_node *drawn = &scene->nodes[node];
        if (drawn->mesh < 0) continue;
        const fx_import_mesh *mesh = &scene->meshes[drawn->mesh];
        bool any = false;
        for (uint32_t surface = 0; surface < mesh->surface_count && !any; surface++) any = is_face(mesh, surface);
        if (!any) continue;
        vertex_places places = places_of(context, scene, world, node);
        uint8_t *seen = SCRATCH_ARRAY(context, uint8_t, mesh->vertex_count + 1);
        memset(seen, 0, mesh->vertex_count + 1);
        for (uint32_t surface = 0; surface < mesh->surface_count; surface++) {
            if (!is_face(mesh, surface)) continue;
            const fx_import_surface *run = &mesh->surfaces[surface];
            for (uint32_t at = 0; at < run->index_count; at++) {
                uint32_t vertex = mesh->indices[run->first_index + at];
                if (seen[vertex]) continue;
                seen[vertex] = 1;
                vec3 place = mat4_point(vertex_matrix(&places, vertex), v3_load(mesh->positions + (size_t)vertex * 3));
                *LIST_PUSH(context->scratch, &points, vec3) = quat_rotate(into_frame, place);
            }
        }
    }
    if (points.count < LEAST_FACE_VERTICES) return;
    vec3 center, radii;
    fit_ellipsoid(LIST_AT(points, vec3), points.count, &center, &radii);
    vec3 world_center = quat_rotate(facing, center);

    /* Kept in the head bone's space. */
    uint32_t head_node = (uint32_t)avatar->human_bones[FX_HUMAN_HEAD];
    vec3 head_place, head_size;
    quat head_turn;
    mat4_decompose(world[head_node], &head_place, &head_turn, &head_size);
    mat4 head_inverse;
    if (!mat4_invert(world[head_node], &head_inverse)) return;
    quat head_back = { -head_turn.x, -head_turn.y, -head_turn.z, head_turn.w };
    quat axes = quat_norm(quat_mul(head_back, facing));
    float size = maxf(fabsf(head_size.x), 1e-6f);
    avatar->head.found = 1;
    v3_store(mat4_point(head_inverse, world_center), avatar->head.center);
    avatar->head.rotation[0] = axes.x, avatar->head.rotation[1] = axes.y, avatar->head.rotation[2] = axes.z, avatar->head.rotation[3] = axes.w;
    v3_store(v3_scale(radii, 1 / size), avatar->head.radii);

    /* The face's normals: round the ellipsoid on the face's skin, its own elsewhere. */
    for (uint32_t node = 0; node < scene->node_count; node++) {
        const fx_import_node *drawn = &scene->nodes[node];
        if (drawn->mesh < 0) continue;
        fx_import_mesh *mesh = &SCENE_MESHES(held)[drawn->mesh];
        if (mesh->face_normals != NULL) continue;
        bool any = false;
        for (uint32_t surface = 0; surface < mesh->surface_count && !any; surface++) any = is_face(mesh, surface);
        if (!any) continue;
        vertex_places places = places_of(context, scene, world, node);
        float *made = KEEP_ARRAY(context, float, (size_t)mesh->vertex_count * 3 + 3);
        memcpy(made, mesh->normals, sizeof(float) * mesh->vertex_count * 3);
        for (uint32_t surface = 0; surface < mesh->surface_count; surface++) {
            if (!is_face(mesh, surface)) continue;
            const fx_import_surface *run = &mesh->surfaces[surface];
            for (uint32_t at = 0; at < run->index_count; at++) {
                uint32_t vertex = mesh->indices[run->first_index + at];
                mat4 matrix = vertex_matrix(&places, vertex);
                vec3 place = quat_rotate(into_frame, mat4_point(matrix, v3_load(mesh->positions + (size_t)vertex * 3)));
                vec3 local = v3_sub(place, center);
                vec3 gradient = v3(local.x / (radii.x * radii.x), local.y / (radii.y * radii.y), local.z / (radii.z * radii.z));
                vec3 outward = quat_rotate(facing, v3_norm_or(gradient, v3(0, 0, 1)));
                /* Back into the mesh's space: a normal goes by the transpose there. */
                const float *m = matrix.m;
                vec3 back = v3(m[0] * outward.x + m[1] * outward.y + m[2] * outward.z, m[4] * outward.x + m[5] * outward.y + m[6] * outward.z,
                               m[8] * outward.x + m[9] * outward.y + m[10] * outward.z);
                v3_store(v3_norm_or(back, v3_load(mesh->normals + (size_t)vertex * 3)), made + (size_t)vertex * 3);
            }
        }
        mesh->face_normals = made;
    }
}
