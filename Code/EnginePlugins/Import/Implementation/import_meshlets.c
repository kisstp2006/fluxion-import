/* SPDX-License-Identifier: BSD-2-Clause */

/* A mesh cut into meshlets, each of one surface, grown triangle by
 * triangle from those that bring the fewest new vertices; and the cluster
 * LOD hierarchy over them: meshlets in groups of four by place, each
 * group's triangles simplified to half by collapsing edges onto the mesh's
 * own vertices with the least quadric error - its border kept, so groups
 * meet without a crack - and cut into the next level's meshlets. A mesh
 * with morphs keeps its one level, as a morph moves vertices a coarser
 * level may have let go; a skinned one never joins vertices whose bones
 * differ, so no triangle stretches across a joint. */

#include <float.h>

#include "import_internal.h"

enum {
    MAX_VERTICES = FX_IMPORT_MESHLET_VERTICES,
    MAX_TRIANGLES = FX_IMPORT_MESHLET_TRIANGLES,
    GROUP_SIZE = 4,
    MAX_LEVELS = 16,
};

/* No local vertex, no meshlet, no group yet: not an enum, which MSVC makes an int. */
#define NOT_LOCAL UINT32_MAX

/* A level's triangles must come to at most this share of the group's, or
 * the group is as coarse as it gets. */
#define MOST_KEPT 0.85f

/* What the meshlets are grown into. */
typedef struct meshlet_lists {
    list meshlets;   /* fx_import_meshlet */
    list vertices;   /* uint32_t */
    list triangles;  /* uint8_t, three a triangle */
} meshlet_lists;

/* Mesh vertices to local ones, for a set of triangles at a time. */
typedef struct local_vertices {
    uint32_t *local_of;   /* a mesh vertex's local index, or NOT_LOCAL */
    list touched;         /* the mesh vertices given one */
} local_vertices;

static uint32_t make_local(import_context *context, local_vertices *map, uint32_t vertex)
{
    if (map->local_of[vertex] == NOT_LOCAL) {
        map->local_of[vertex] = map->touched.count;
        *LIST_PUSH(context->scratch, &map->touched, uint32_t) = vertex;
    }
    return map->local_of[vertex];
}

static void clear_local(local_vertices *map)
{
    const uint32_t *touched = LIST_AT(map->touched, uint32_t);
    for (uint32_t at = 0; at < map->touched.count; at++) map->local_of[touched[at]] = NOT_LOCAL;
    map->touched.count = 0;
}

/* ------------------------------------------------------------------ bounds */

/* A sphere round `count` points: their box's centre, out to the farthest. */
static void sphere_of(const float *positions, const uint32_t *vertices, uint32_t count, float *center, float *radius)
{
    vec3 low = v3(FLT_MAX, FLT_MAX, FLT_MAX), high = v3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (uint32_t at = 0; at < count; at++) {
        vec3 place = v3_load(positions + (size_t)vertices[at] * 3);
        low = v3_min(low, place);
        high = v3_max(high, place);
    }
    vec3 middle = count > 0 ? v3_scale(v3_add(low, high), 0.5f) : v3(0, 0, 0);
    float farthest = 0;
    for (uint32_t at = 0; at < count; at++) farthest = maxf(farthest, v3_length(v3_sub(v3_load(positions + (size_t)vertices[at] * 3), middle)));
    v3_store(middle, center);
    *radius = farthest;
}

/* The sphere round two spheres. */
static void merge_spheres(float *center, float *radius, const float *other_center, float other_radius)
{
    vec3 first = v3_load(center), second = v3_load(other_center);
    vec3 between = v3_sub(second, first);
    float distance = v3_length(between);
    if (distance + other_radius <= *radius) return;
    if (distance + *radius <= other_radius) {
        v3_store(second, center);
        *radius = other_radius;
        return;
    }
    float grown = (distance + *radius + other_radius) * 0.5f;
    vec3 middle = v3_add(first, v3_scale(between, (grown - *radius) / maxf(distance, 1e-20f)));
    v3_store(middle, center);
    *radius = grown;
}

/* A meshlet's sphere and the cone its triangles face within: seen from its
 * back where dot(normalize(cone_apex - eye), cone_axis) >= cone_cutoff,
 * the cutoff 1 for a cone too wide to tell. */
static void meshlet_bounds(const float *positions, const uint32_t *vertices, const uint8_t *triangles, fx_import_meshlet *meshlet)
{
    sphere_of(positions, vertices, meshlet->vertex_count, meshlet->center, &meshlet->radius);
    vec3 normals[MAX_TRIANGLES];
    vec3 axis = v3(0, 0, 0);
    uint32_t facing = 0;
    for (uint32_t at = 0; at < meshlet->triangle_count; at++) {
        const uint8_t *corner = triangles + at * 3;
        vec3 a = v3_load(positions + (size_t)vertices[corner[0]] * 3), b = v3_load(positions + (size_t)vertices[corner[1]] * 3),
             c = v3_load(positions + (size_t)vertices[corner[2]] * 3);
        vec3 normal = v3_cross(v3_sub(b, a), v3_sub(c, a));
        float area = v3_length(normal);
        if (area <= 1e-30f) continue;
        normals[facing++] = v3_scale(normal, 1 / area);
        axis = v3_add(axis, normal);
    }
    meshlet->cone_cutoff = 1;
    v3_store(v3(0, 0, 0), meshlet->cone_axis);
    memcpy(meshlet->cone_apex, meshlet->center, sizeof(float) * 3);
    if (facing == 0) return;
    axis = v3_norm_or(axis, v3(0, 0, 1));
    float least = 1;
    for (uint32_t at = 0; at < facing; at++) least = minf(least, v3_dot(normals[at], axis));
    v3_store(axis, meshlet->cone_axis);
    if (least <= 0.1f) return;
    /* The apex: back along the axis until every triangle's plane is in front of it. */
    vec3 center = v3_load(meshlet->center);
    float back = 0;
    uint32_t normal_at = 0;
    for (uint32_t at = 0; at < meshlet->triangle_count; at++) {
        const uint8_t *corner = triangles + at * 3;
        vec3 a = v3_load(positions + (size_t)vertices[corner[0]] * 3), b = v3_load(positions + (size_t)vertices[corner[1]] * 3),
             c = v3_load(positions + (size_t)vertices[corner[2]] * 3);
        if (v3_length(v3_cross(v3_sub(b, a), v3_sub(c, a))) <= 1e-30f) continue;
        vec3 normal = normals[normal_at++];
        float along = v3_dot(normal, axis);
        back = maxf(back, v3_dot(v3_sub(center, a), normal) / along);
    }
    v3_store(v3_sub(center, v3_scale(axis, back)), meshlet->cone_apex);
    /* sin of the widest angle off the axis: cos(90 degrees less it). */
    meshlet->cone_cutoff = sqrtf(maxf(0, 1 - least * least));
}

/* ----------------------------------------------------------------- growing */

/* The meshlets of `triangle_count` triangles of mesh vertices `indices`. */
static void grow_meshlets(import_context *context, const fx_import_mesh *mesh, local_vertices *map, const uint32_t *indices, uint32_t triangle_count,
                          uint32_t surface, uint32_t level, meshlet_lists *out)
{
    if (triangle_count == 0) return;
    /* Each local vertex's triangles. */
    uint32_t *corners = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count * 3);
    for (uint32_t at = 0; at < triangle_count * 3; at++) corners[at] = make_local(context, map, indices[at]);
    uint32_t vertex_count = map->touched.count;
    uint32_t *first = SCRATCH_ARRAY(context, uint32_t, vertex_count + 1);
    uint32_t *live = SCRATCH_ARRAY(context, uint32_t, vertex_count + 1);
    memset(first, 0, sizeof(uint32_t) * (vertex_count + 1));
    for (uint32_t at = 0; at < triangle_count * 3; at++) first[corners[at] + 1]++;
    for (uint32_t vertex = 0; vertex < vertex_count; vertex++) first[vertex + 1] += first[vertex];
    memcpy(live, first, sizeof(uint32_t) * vertex_count);
    uint32_t *adjacent = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count * 3);
    for (uint32_t at = 0; at < triangle_count * 3; at++) adjacent[live[corners[at]]++] = at / 3;
    uint8_t *used = SCRATCH_ARRAY(context, uint8_t, triangle_count);
    memset(used, 0, triangle_count);
    /* Where each vertex is in the meshlet being grown, and since when. */
    uint8_t *slot = SCRATCH_ARRAY(context, uint8_t, vertex_count + 1);
    uint32_t *stamp = SCRATCH_ARRAY(context, uint32_t, vertex_count + 1);
    memset(stamp, 0, sizeof(uint32_t) * (vertex_count + 1));
    uint32_t *candidates = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count + 1);
    uint32_t *seen = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count + 1);
    memset(seen, 0, sizeof(uint32_t) * triangle_count);

    uint32_t meshlet_vertices[MAX_VERTICES];
    uint8_t meshlet_triangles[MAX_TRIANGLES * 3];
    uint32_t next_unused = 0, generation = 0, done = 0;
    while (done < triangle_count) {
        generation++;
        uint32_t vertices_in = 0, triangles_in = 0, candidate_count = 0;
        for (;;) {
            /* The candidate bringing the fewest new vertices, or the next unused for a new start. */
            uint32_t best = NOT_LOCAL, best_new = 4;
            for (uint32_t at = 0; at < candidate_count;) {
                uint32_t triangle = candidates[at];
                if (used[triangle]) {
                    candidates[at] = candidates[--candidate_count];
                    continue;
                }
                uint32_t fresh = 0;
                for (uint32_t corner = 0; corner < 3; corner++) fresh += stamp[corners[triangle * 3 + corner]] != generation;
                if (fresh < best_new || (fresh == best_new && triangle < best)) {
                    best = triangle;
                    best_new = fresh;
                }
                at++;
            }
            if (best == NOT_LOCAL) {
                /* Nothing touches it: go on further on, while this one has room. */
                while (next_unused < triangle_count && used[next_unused]) next_unused++;
                if (next_unused >= triangle_count) break;
                best = next_unused;
                best_new = 0;
                for (uint32_t corner = 0; corner < 3; corner++) best_new += stamp[corners[best * 3 + corner]] != generation;
            }
            if (vertices_in + best_new > MAX_VERTICES || triangles_in >= MAX_TRIANGLES) break;
            used[best] = 1;
            done++;
            for (uint32_t corner = 0; corner < 3; corner++) {
                uint32_t vertex = corners[best * 3 + corner];
                if (stamp[vertex] != generation) {
                    stamp[vertex] = generation;
                    slot[vertex] = (uint8_t)vertices_in;
                    meshlet_vertices[vertices_in++] = map->touched.count > 0 ? LIST_AT(map->touched, uint32_t)[vertex] : 0;
                    for (uint32_t at = first[vertex]; at < first[vertex + 1]; at++) {
                        uint32_t neighbour = adjacent[at];
                        if (!used[neighbour] && seen[neighbour] != generation) {
                            seen[neighbour] = generation;
                            candidates[candidate_count++] = neighbour;
                        }
                    }
                }
                meshlet_triangles[triangles_in * 3 + corner] = slot[vertex];
            }
            triangles_in++;
            if (done == triangle_count) break;
        }
        if (triangles_in == 0) break;
        fx_import_meshlet *meshlet = LIST_PUSH(context->scratch, &out->meshlets, fx_import_meshlet);
        memset(meshlet, 0, sizeof *meshlet);
        meshlet->vertex_offset = out->vertices.count;
        meshlet->triangle_offset = out->triangles.count;
        meshlet->vertex_count = vertices_in;
        meshlet->triangle_count = triangles_in;
        meshlet->surface = surface;
        meshlet->level = level;
        meshlet->group = NOT_LOCAL;
        meshlet->parent_error = FLT_MAX;
        for (uint32_t at = 0; at < vertices_in; at++) *LIST_PUSH(context->scratch, &out->vertices, uint32_t) = meshlet_vertices[at];
        for (uint32_t at = 0; at < triangles_in * 3; at++) *LIST_PUSH(context->scratch, &out->triangles, uint8_t) = meshlet_triangles[at];
        meshlet_bounds(mesh->positions, meshlet_vertices, meshlet_triangles, meshlet);
        memcpy(meshlet->lod_center, meshlet->center, sizeof(float) * 3);
        meshlet->lod_radius = meshlet->radius;
    }
    clear_local(map);
}

/* -------------------------------------------------------------- simplifying */

/* A plane's quadric: the squared distance to it, as ten numbers. */
typedef struct quadric {
    double a2, ab, ac, ad, b2, bc, bd, c2, cd, d2;
} quadric;

static void quadric_add_plane(quadric *into, vec3 normal, float distance)
{
    double a = normal.x, b = normal.y, c = normal.z, d = distance;
    into->a2 += a * a, into->ab += a * b, into->ac += a * c, into->ad += a * d;
    into->b2 += b * b, into->bc += b * c, into->bd += b * d;
    into->c2 += c * c, into->cd += c * d, into->d2 += d * d;
}

static void quadric_add(quadric *into, const quadric *other)
{
    into->a2 += other->a2, into->ab += other->ab, into->ac += other->ac, into->ad += other->ad;
    into->b2 += other->b2, into->bc += other->bc, into->bd += other->bd;
    into->c2 += other->c2, into->cd += other->cd, into->d2 += other->d2;
}

static double quadric_error(const quadric *held, vec3 at)
{
    double x = at.x, y = at.y, z = at.z;
    double value = held->a2 * x * x + 2 * held->ab * x * y + 2 * held->ac * x * z + 2 * held->ad * x + held->b2 * y * y + 2 * held->bc * y * z +
                   2 * held->bd * y + held->c2 * z * z + 2 * held->cd * z + held->d2;
    return value > 0 ? value : 0;
}

typedef struct collapse {
    uint32_t from;
    uint32_t to;
    float error;
} collapse;

enum { RADIX_BITS = 11, RADIX_DIGITS = 1 << RADIX_BITS, ERROR_BITS = 32 };

/* The collapses by error, least first: a radix sort of the error's bits,
 * which order as the errors do, none being below nought. Returns which of
 * the two arrays holds them. */
static collapse *sort_collapses(collapse *edges, collapse *spare, uint32_t count)
{
    uint32_t counts[RADIX_DIGITS];
    for (uint32_t shift = 0; shift < ERROR_BITS; shift += RADIX_BITS) {
        memset(counts, 0, sizeof counts);
        for (uint32_t at = 0; at < count; at++) {
            uint32_t bits;
            memcpy(&bits, &edges[at].error, sizeof bits);
            counts[bits >> shift & (RADIX_DIGITS - 1)]++;
        }
        uint32_t sum = 0;
        for (uint32_t digit = 0; digit < RADIX_DIGITS; digit++) {
            uint32_t held = counts[digit];
            counts[digit] = sum;
            sum += held;
        }
        for (uint32_t at = 0; at < count; at++) {
            uint32_t bits;
            memcpy(&bits, &edges[at].error, sizeof bits);
            spare[counts[bits >> shift & (RADIX_DIGITS - 1)]++] = edges[at];
        }
        collapse *sorted = spare;
        spare = edges;
        edges = sorted;
    }
    return edges;
}

/* The triangles of `corners` - local vertices - collapsed edge by edge
 * until there are `target` or no collapse is left that keeps the locked
 * vertices, turns no triangle over and stays under `limit`. Returns the
 * triangles left, written over the front of `corners`, and the error. */
static uint32_t simplify(import_context *context, const float *positions, const uint32_t *mesh_vertex, const uint8_t *locked, uint32_t vertex_count,
                         uint32_t *corners, uint32_t triangle_count, uint32_t target, float *error)
{
    quadric *quadrics = SCRATCH_ARRAY(context, quadric, vertex_count);
    memset(quadrics, 0, sizeof(quadric) * vertex_count);
    for (uint32_t triangle = 0; triangle < triangle_count; triangle++) {
        const uint32_t *corner = corners + triangle * 3;
        vec3 a = v3_load(positions + (size_t)mesh_vertex[corner[0]] * 3), b = v3_load(positions + (size_t)mesh_vertex[corner[1]] * 3),
             c = v3_load(positions + (size_t)mesh_vertex[corner[2]] * 3);
        vec3 normal = v3_norm_or(v3_cross(v3_sub(b, a), v3_sub(c, a)), v3(0, 0, 0));
        if (normal.x == 0 && normal.y == 0 && normal.z == 0) continue;
        for (uint32_t at = 0; at < 3; at++) quadric_add_plane(&quadrics[corner[at]], normal, -v3_dot(normal, a));
    }
    uint32_t *remap = SCRATCH_ARRAY(context, uint32_t, vertex_count);
    for (uint32_t vertex = 0; vertex < vertex_count; vertex++) remap[vertex] = vertex;
    uint8_t *touched = SCRATCH_ARRAY(context, uint8_t, vertex_count);
    uint32_t *first = SCRATCH_ARRAY(context, uint32_t, vertex_count + 1);
    uint32_t *adjacent = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count * 3 + 1);
    /* Each edge either way, from the side whose first end is the lower: at
     * most two sides of a triangle. */
    collapse *edge_room = SCRATCH_ARRAY(context, collapse, (size_t)triangle_count * 4 + 1);
    collapse *spare = SCRATCH_ARRAY(context, collapse, (size_t)triangle_count * 4 + 1);
    float worst = 0;
    uint32_t alive = triangle_count;
    for (uint32_t pass = 0; pass < 32 && alive > target; pass++) {
        /* Each vertex's triangles as they are now. */
        memset(first, 0, sizeof(uint32_t) * (vertex_count + 1));
        for (uint32_t at = 0; at < alive * 3; at++) first[corners[at] + 1]++;
        for (uint32_t vertex = 0; vertex < vertex_count; vertex++) first[vertex + 1] += first[vertex];
        for (uint32_t at = 0; at < alive * 3; at++) adjacent[first[corners[at]]++] = at / 3;
        for (uint32_t vertex = vertex_count; vertex > 0; vertex--) first[vertex] = first[vertex - 1];
        first[0] = 0;
        /* Every edge, each way it may go: an inner edge is two triangles'
         * sides, one each way, so the lower-first side stands for it. */
        uint32_t edge_count = 0;
        for (uint32_t triangle = 0; triangle < alive; triangle++)
            for (uint32_t side = 0; side < 3; side++) {
                uint32_t a = corners[triangle * 3 + side], b = corners[triangle * 3 + (side + 1) % 3];
                if (a > b) continue;
                for (uint32_t way = 0; way < 2; way++) {
                    uint32_t from = way == 0 ? a : b, to = way == 0 ? b : a;
                    if (locked[from]) continue;
                    quadric both = quadrics[from];
                    quadric_add(&both, &quadrics[to]);
                    edge_room[edge_count++] = (collapse){ from, to, (float)quadric_error(&both, v3_load(positions + (size_t)mesh_vertex[to] * 3)) };
                }
            }
        if (edge_count == 0) break;
        collapse *edges = sort_collapses(edge_room, spare, edge_count);
        memset(touched, 0, vertex_count);
        uint32_t budget = (alive - target) / 2 + 1, made = 0;
        for (uint32_t at = 0; at < edge_count && made < budget; at++) {
            collapse *edge = &edges[at];
            if (touched[edge->from] || touched[edge->to] || remap[edge->from] != edge->from || remap[edge->to] != edge->to) continue;
            /* No triangle of `from` may turn over or fold flat. */
            vec3 target_place = v3_load(positions + (size_t)mesh_vertex[edge->to] * 3);
            bool flips = false;
            for (uint32_t near = first[edge->from]; near < first[edge->from + 1] && !flips; near++) {
                const uint32_t *corner = corners + adjacent[near] * 3;
                if (corner[0] == edge->to || corner[1] == edge->to || corner[2] == edge->to) continue;
                vec3 places[3], moved[3];
                for (uint32_t c = 0; c < 3; c++) {
                    places[c] = v3_load(positions + (size_t)mesh_vertex[corner[c]] * 3);
                    moved[c] = corner[c] == edge->from ? target_place : places[c];
                }
                vec3 before = v3_cross(v3_sub(places[1], places[0]), v3_sub(places[2], places[0]));
                vec3 after = v3_cross(v3_sub(moved[1], moved[0]), v3_sub(moved[2], moved[0]));
                flips = v3_dot(before, after) <= 0.25f * v3_length(before) * v3_length(after);
            }
            if (flips) continue;
            remap[edge->from] = edge->to;
            quadric_add(&quadrics[edge->to], &quadrics[edge->from]);
            /* What the triangles of both touch stays as it is for this pass. */
            for (uint32_t near = first[edge->from]; near < first[edge->from + 1]; near++)
                for (uint32_t c = 0; c < 3; c++) touched[corners[adjacent[near] * 3 + c]] = 1;
            for (uint32_t near = first[edge->to]; near < first[edge->to + 1]; near++)
                for (uint32_t c = 0; c < 3; c++) touched[corners[adjacent[near] * 3 + c]] = 1;
            worst = edge->error > worst ? edge->error : worst;
            /* Each collapse takes about two triangles. */
            made++;
        }
        if (made == 0) break;
        /* The triangles again, without those that fell flat. */
        uint32_t kept = 0;
        for (uint32_t triangle = 0; triangle < alive; triangle++) {
            uint32_t a = remap[corners[triangle * 3]], b = remap[corners[triangle * 3 + 1]], c = remap[corners[triangle * 3 + 2]];
            if (a == b || b == c || a == c) continue;
            corners[kept * 3] = a, corners[kept * 3 + 1] = b, corners[kept * 3 + 2] = c;
            kept++;
        }
        alive = kept;
    }
    *error = sqrtf(worst);
    return alive;
}

/* ------------------------------------------------------------ the levels */

/* Each meshlet's group: those near each other by the order of their centres along a Morton curve. */
static uint64_t spread_bits(uint32_t value)
{
    uint64_t out = value & 0x1FFFFF;
    out = (out | out << 32) & 0x1F00000000FFFFull;
    out = (out | out << 16) & 0x1F0000FF0000FFull;
    out = (out | out << 8) & 0x100F00F00F00F00Full;
    out = (out | out << 4) & 0x10C30C30C30C30C3ull;
    out = (out | out << 2) & 0x1249249249249249ull;
    return out;
}

typedef struct ordered {
    uint64_t key;
    uint32_t meshlet;
} ordered;

static int by_key(const void *first, const void *second)
{
    uint64_t a = ((const ordered *)first)->key, b = ((const ordered *)second)->key;
    return a < b ? -1 : a > b ? 1 : 0;
}

/* Each vertex's part: its strongest bone, where the mesh is skinned. */
static uint32_t *parts_of(import_context *context, const fx_import_mesh *mesh)
{
    if (mesh->joints == NULL) return NULL;
    uint32_t *parts = SCRATCH_ARRAY(context, uint32_t, mesh->vertex_count + 1);
    for (uint32_t vertex = 0; vertex < mesh->vertex_count; vertex++) {
        const float *weights = mesh->weights + (size_t)vertex * 4;
        uint32_t strongest = 0;
        for (uint32_t slot = 1; slot < 4; slot++)
            if (weights[slot] > weights[strongest]) strongest = slot;
        parts[vertex] = mesh->joints[(size_t)vertex * 4 + strongest];
    }
    return parts;
}

void meshlets_build(import_context *context, fx_import_mesh *mesh, bool cluster_lod)
{
    meshlet_lists out = { { 0 }, { 0 }, { 0 } };
    list groups = { 0 };
    local_vertices map = { SCRATCH_ARRAY(context, uint32_t, mesh->vertex_count + 1), { 0 } };
    memset(map.local_of, 0xFF, sizeof(uint32_t) * (mesh->vertex_count + 1));
    bool levels = cluster_lod && mesh->morph_count == 0;
    const uint32_t *parts = levels ? parts_of(context, mesh) : NULL;
    uint32_t level_count = 1;

    for (uint32_t surface = 0; surface < mesh->surface_count; surface++) {
        const fx_import_surface *run = &mesh->surfaces[surface];
        uint32_t level_start = out.meshlets.count;
        grow_meshlets(context, mesh, &map, mesh->indices + run->first_index, run->index_count / 3, surface, 0, &out);
        uint32_t level = 0;
        /* Coarser and coarser, while there is more than one meshlet to group. */
        while (levels && level + 1 < MAX_LEVELS) {
            uint32_t level_end = out.meshlets.count, count = level_end - level_start;
            if (count <= 1) break;
            ordered *order = SCRATCH_ARRAY(context, ordered, count);
            fx_import_meshlet *meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
            vec3 low = v3(FLT_MAX, FLT_MAX, FLT_MAX), high = v3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
            for (uint32_t at = 0; at < count; at++) {
                vec3 center = v3_load(meshlets[level_start + at].center);
                low = v3_min(low, center), high = v3_max(high, center);
            }
            vec3 extent = v3_sub(high, low);
            float largest = maxf(extent.x, maxf(extent.y, extent.z));
            float scale = largest > 0 ? 2097151.0f / largest : 0;
            for (uint32_t at = 0; at < count; at++) {
                vec3 place = v3_scale(v3_sub(v3_load(meshlets[level_start + at].center), low), scale);
                order[at].key = spread_bits((uint32_t)place.x) | spread_bits((uint32_t)place.y) << 1 | spread_bits((uint32_t)place.z) << 2;
                order[at].meshlet = level_start + at;
            }
            qsort(order, count, sizeof(ordered), by_key);
            bool coarser = false;
            for (uint32_t start = 0; start < count; start += GROUP_SIZE) {
                uint32_t members = min_u32(GROUP_SIZE, count - start);
                /* The group's triangles, as mesh vertices; its sphere and error round its meshlets'. */
                uint32_t triangle_total = 0;
                float group_error = 0, group_center[3], group_radius;
                meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
                memcpy(group_center, meshlets[order[start].meshlet].lod_center, sizeof group_center);
                group_radius = meshlets[order[start].meshlet].lod_radius;
                for (uint32_t at = 0; at < members; at++) {
                    const fx_import_meshlet *member = &meshlets[order[start + at].meshlet];
                    triangle_total += member->triangle_count;
                    group_error = maxf(group_error, member->lod_error);
                    merge_spheres(group_center, &group_radius, member->lod_center, member->lod_radius);
                }
                uint32_t *corners = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_total * 3);
                uint32_t written = 0;
                for (uint32_t at = 0; at < members; at++) {
                    const fx_import_meshlet *member = &meshlets[order[start + at].meshlet];
                    const uint32_t *vertices = LIST_AT(out.vertices, uint32_t) + member->vertex_offset;
                    const uint8_t *triangles = LIST_AT(out.triangles, uint8_t) + member->triangle_offset;
                    for (uint32_t corner = 0; corner < member->triangle_count * 3; corner++) corners[written++] = vertices[triangles[corner]];
                }
                /* Locally: what is kept fixed is the group's border, where two parts meet, and where pictures part. */
                for (uint32_t at = 0; at < written; at++) corners[at] = make_local(context, &map, corners[at]);
                uint32_t local_count = map.touched.count;
                const uint32_t *mesh_vertex = LIST_AT(map.touched, uint32_t);
                uint8_t *locked = SCRATCH_ARRAY(context, uint8_t, local_count + 1);
                memset(locked, 0, local_count + 1);
                /* An edge used once is a border: its two ends are kept. */
                uint32_t edge_room = 16;
                while (edge_room < written * 2) edge_room *= 2;
                uint64_t *edge_keys = SCRATCH_ARRAY(context, uint64_t, edge_room);
                uint32_t *edge_uses = SCRATCH_ARRAY(context, uint32_t, edge_room);
                memset(edge_keys, 0xFF, sizeof(uint64_t) * edge_room);
                for (uint32_t at = 0; at < written; at++) {
                    uint32_t a = corners[at], b = corners[at - at % 3 + (at % 3 + 1) % 3];
                    uint64_t key = a < b ? (uint64_t)a << 32 | b : (uint64_t)b << 32 | a;
                    uint32_t slot = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (edge_room - 1);
                    while (edge_keys[slot] != UINT64_MAX && edge_keys[slot] != key) slot = (slot + 1) & (edge_room - 1);
                    if (edge_keys[slot] == UINT64_MAX) {
                        edge_keys[slot] = key;
                        edge_uses[slot] = 0;
                    }
                    edge_uses[slot]++;
                    if (parts != NULL && parts[mesh_vertex[a]] != parts[mesh_vertex[b]]) locked[a] = locked[b] = 1;
                }
                for (uint32_t slot = 0; slot < edge_room; slot++)
                    if (edge_keys[slot] != UINT64_MAX && edge_uses[slot] == 1) locked[edge_keys[slot] >> 32] = locked[edge_keys[slot] & 0xFFFFFFFF] = 1;
                uint32_t triangle_count = written / 3;
                float simplified_error = 0;
                uint32_t left = simplify(context, mesh->positions, mesh_vertex, locked, local_count, corners, triangle_count, triangle_count / 2, &simplified_error);
                for (uint32_t at = 0; at < left * 3; at++) corners[at] = mesh_vertex[corners[at]];
                clear_local(&map);

                fx_import_meshlet_group *group = LIST_PUSH(context->scratch, &groups, fx_import_meshlet_group);
                uint32_t group_index = groups.count - 1;
                group->level = level;
                group->first_meshlet = 0;
                group->meshlet_count = members;
                memcpy(group->center, group_center, sizeof group_center);
                group->radius = group_radius;
                bool stuck = (float)left > MOST_KEPT * (float)triangle_count || left == 0;
                /* An error that grows from each level to the next, so one of each overlap is drawn. */
                float error = stuck ? FLT_MAX : maxf(group_error + simplified_error, nextafterf(group_error, FLT_MAX));
                group->error = error;
                meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
                for (uint32_t at = 0; at < members; at++) {
                    fx_import_meshlet *member = &meshlets[order[start + at].meshlet];
                    member->group = group_index;
                    member->parent_error = error;
                    memcpy(member->parent_center, group_center, sizeof group_center);
                    member->parent_radius = group_radius;
                }
                if (stuck) continue;
                uint32_t made_from = out.meshlets.count;
                grow_meshlets(context, mesh, &map, corners, left, surface, level + 1, &out);
                meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
                for (uint32_t at = made_from; at < out.meshlets.count; at++) {
                    meshlets[at].lod_error = error;
                    memcpy(meshlets[at].lod_center, group_center, sizeof group_center);
                    meshlets[at].lod_radius = group_radius;
                }
                coarser = true;
            }
            level_start = level_end;
            if (!coarser) break;
            level++;
            level_count = max_u32(level_count, level + 1);
        }
        /* The coarsest meshlets, which nothing replaces: a group of their own. */
        uint32_t end = out.meshlets.count;
        fx_import_meshlet *meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
        uint32_t loose = 0;
        for (uint32_t at = level_start; at < end; at++) loose += meshlets[at].group == NOT_LOCAL && meshlets[at].level == level;
        if (loose > 0) {
            fx_import_meshlet_group *group = LIST_PUSH(context->scratch, &groups, fx_import_meshlet_group);
            uint32_t group_index = groups.count - 1;
            memset(group, 0, sizeof *group);
            group->level = level;
            group->error = FLT_MAX;
            bool first_one = true;
            meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
            for (uint32_t at = level_start; at < end; at++) {
                fx_import_meshlet *member = &meshlets[at];
                if (member->level != level || member->group != NOT_LOCAL) continue;
                member->group = group_index;
                memcpy(member->parent_center, member->lod_center, sizeof member->parent_center);
                member->parent_radius = member->lod_radius;
                if (first_one) {
                    memcpy(group->center, member->lod_center, sizeof group->center);
                    group->radius = member->lod_radius;
                    first_one = false;
                } else {
                    merge_spheres(group->center, &group->radius, member->lod_center, member->lod_radius);
                }
                group->meshlet_count++;
            }
        }
    }

    /* Each group's meshlets together: the meshlets in their groups' order. */
    uint32_t meshlet_count = out.meshlets.count, group_count = groups.count;
    fx_import_meshlet *made = LIST_AT(out.meshlets, fx_import_meshlet);
    fx_import_meshlet_group *made_groups = LIST_AT(groups, fx_import_meshlet_group);
    uint32_t *starts = SCRATCH_ARRAY(context, uint32_t, group_count + 1);
    memset(starts, 0, sizeof(uint32_t) * (group_count + 1));
    for (uint32_t at = 0; at < meshlet_count; at++) starts[made[at].group + 1]++;
    for (uint32_t group = 0; group < group_count; group++) starts[group + 1] += starts[group];
    fx_import_meshlet *sorted = KEEP_ARRAY(context, fx_import_meshlet, meshlet_count + 1);
    fx_import_meshlet_group *kept_groups = KEEP_ARRAY(context, fx_import_meshlet_group, group_count + 1);
    for (uint32_t group = 0; group < group_count; group++) {
        kept_groups[group] = made_groups[group];
        kept_groups[group].first_meshlet = starts[group];
        kept_groups[group].meshlet_count = 0;
    }
    for (uint32_t at = 0; at < meshlet_count; at++) {
        uint32_t group = made[at].group;
        sorted[kept_groups[group].first_meshlet + kept_groups[group].meshlet_count++] = made[at];
    }
    uint32_t *vertices = KEEP_ARRAY(context, uint32_t, out.vertices.count + 1);
    uint8_t *triangles = KEEP_ARRAY(context, uint8_t, out.triangles.count + 1);
    if (out.vertices.count > 0) memcpy(vertices, out.vertices.items, sizeof(uint32_t) * out.vertices.count);
    if (out.triangles.count > 0) memcpy(triangles, out.triangles.items, out.triangles.count);
    mesh->meshlets = sorted;
    mesh->meshlet_count = meshlet_count;
    mesh->meshlet_vertices = vertices;
    mesh->meshlet_vertex_count = out.vertices.count;
    mesh->meshlet_triangles = triangles;
    mesh->meshlet_triangle_count = out.triangles.count / 3;
    mesh->meshlet_groups = kept_groups;
    mesh->meshlet_group_count = group_count;
    mesh->lod_level_count = level_count;
}
