/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* A mesh cut into meshlets, each of one surface, grown triangle by
 * triangle from those that bring the fewest new vertices; and the cluster
 * LOD hierarchy over them. Meshlets are grouped by the places they share:
 * each group is started at the first meshlet left in space order and grown
 * by the one sharing the most with it, until it has triangles enough to
 * halve. Each group's triangles are simplified to half by collapsing edges
 * onto the mesh's own vertices with the least quadric error - the mean
 * squared distance, by area, from the planes a vertex has taken in, so that
 * an error is a distance - with its border kept, so groups meet without a
 * crack, and cut into the next level's meshlets. A group that cannot be
 * simplified enough is tried again at the next level, grouped otherwise.
 *
 * Growing and simplifying see the surface rather than its vertices:
 * vertices at one place are one corner of it, so triangles that meet only
 * at a place are neighbours, and an edge split only for its normals - a
 * hard edge, or a mesh written flat - is collapsed across like any other,
 * each corner of what is left taking the vertex there whose normal is
 * nearest its triangle's own. A seam of the pictures is kept: the vertices
 * on each side of it move only along it, each side onto its own side. A
 * morphed mesh's collapses cost what the morphs would move the two ends
 * apart, so its coarser levels keep what a morph moves and still move with
 * it; a skinned one never joins vertices whose bones differ, so no triangle
 * stretches across a joint. */

#include <float.h>

#include "import_internal.h"

enum {
    MAX_VERTICES = FX_IMPORT_MESHLET_VERTICES,
    MAX_TRIANGLES = FX_IMPORT_MESHLET_TRIANGLES,
    /* A group takes meshlets until it has more triangles than this, or this many meshlets. */
    GROUP_TRIANGLES = 3 * FX_IMPORT_MESHLET_TRIANGLES,
    GROUP_MOST = 16,
    /* How many groups a meshlet is tried in that cannot be simplified enough before it is left as it is. */
    MOST_TRIES = 2,
    /* Where a pending meshlet's tries are kept, above its index. */
    TRIES_SHIFT = 30,
    /* The most meshlets a place joins as neighbours: a fan's middle, shared by more, joins none. */
    PLACE_MEETS = 32,
    MAX_LEVELS = 16,
    /* The most sides of the pictures' seams one corner of a collapse may have. */
    MAX_WEDGES = 8,
};

/* No local vertex, no meshlet, no group yet: not an enum, which MSVC makes an int. */
#define NOT_LOCAL UINT32_MAX

/* A level's triangles must come to at most this share of the group's, or
 * the group is as coarse as it gets. */
#define MOST_KEPT 0.85f

/* The thinnest a collapse may leave a triangle, unless it was thinner:
 * twice the root of three times its doubled area over its sides squared,
 * one when equilateral, about a tenth when twenty times as long as wide. */
#define THINNEST 0.15f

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

/* What meshlets grow with: local vertices, local places - a place named by
 * the first mesh vertex there - and each mesh vertex's place. */
typedef struct growing {
    local_vertices vertices;
    local_vertices places;
    const uint32_t *place;
} growing;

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
static void grow_meshlets(import_context *context, const fx_import_mesh *mesh, growing *grow, const uint32_t *indices, uint32_t triangle_count,
                          uint32_t surface, uint32_t level, meshlet_lists *out)
{
    if (triangle_count == 0) return;
    /* Each corner's local vertex and place, and each place's triangles. */
    uint32_t *corners = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count * 3);
    uint32_t *places = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count * 3);
    for (uint32_t at = 0; at < triangle_count * 3; at++) {
        corners[at] = make_local(context, &grow->vertices, indices[at]);
        places[at] = make_local(context, &grow->places, grow->place[indices[at]]);
    }
    uint32_t vertex_count = grow->vertices.touched.count, place_count = grow->places.touched.count;
    uint32_t *first = SCRATCH_ARRAY(context, uint32_t, place_count + 1);
    uint32_t *live = SCRATCH_ARRAY(context, uint32_t, place_count + 1);
    memset(first, 0, sizeof(uint32_t) * (place_count + 1));
    for (uint32_t at = 0; at < triangle_count * 3; at++) first[places[at] + 1]++;
    for (uint32_t place = 0; place < place_count; place++) first[place + 1] += first[place];
    memcpy(live, first, sizeof(uint32_t) * place_count);
    uint32_t *adjacent = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count * 3);
    for (uint32_t at = 0; at < triangle_count * 3; at++) adjacent[live[places[at]]++] = at / 3;
    uint8_t *used = SCRATCH_ARRAY(context, uint8_t, triangle_count);
    memset(used, 0, triangle_count);
    /* Where each vertex is in the meshlet being grown, and since when; since when each place is in it. */
    uint8_t *slot = SCRATCH_ARRAY(context, uint8_t, vertex_count + 1);
    uint32_t *stamp = SCRATCH_ARRAY(context, uint32_t, vertex_count + 1);
    memset(stamp, 0, sizeof(uint32_t) * (vertex_count + 1));
    uint32_t *place_stamp = SCRATCH_ARRAY(context, uint32_t, place_count + 1);
    memset(place_stamp, 0, sizeof(uint32_t) * (place_count + 1));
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
            /* The candidate bringing the fewest new vertices, then places, or the next unused for a new start. */
            uint32_t best = NOT_LOCAL, best_new = 4, best_rank = UINT32_MAX;
            for (uint32_t at = 0; at < candidate_count;) {
                uint32_t triangle = candidates[at];
                if (used[triangle]) {
                    candidates[at] = candidates[--candidate_count];
                    continue;
                }
                uint32_t fresh = 0, fresh_places = 0;
                for (uint32_t corner = 0; corner < 3; corner++) {
                    fresh += stamp[corners[triangle * 3 + corner]] != generation;
                    fresh_places += place_stamp[places[triangle * 3 + corner]] != generation;
                }
                uint32_t rank = fresh * 4 + fresh_places;
                if (rank < best_rank || (rank == best_rank && triangle < best)) {
                    best = triangle;
                    best_new = fresh;
                    best_rank = rank;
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
                uint32_t vertex = corners[best * 3 + corner], place = places[best * 3 + corner];
                if (stamp[vertex] != generation) {
                    stamp[vertex] = generation;
                    slot[vertex] = (uint8_t)vertices_in;
                    meshlet_vertices[vertices_in++] = LIST_AT(grow->vertices.touched, uint32_t)[vertex];
                }
                if (place_stamp[place] != generation) {
                    place_stamp[place] = generation;
                    for (uint32_t at = first[place]; at < first[place + 1]; at++) {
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
        meshlet->source = FX_IMPORT_NO_GROUP;
        meshlet->parent_error = FLT_MAX;
        for (uint32_t at = 0; at < vertices_in; at++) *LIST_PUSH(context->scratch, &out->vertices, uint32_t) = meshlet_vertices[at];
        for (uint32_t at = 0; at < triangles_in * 3; at++) *LIST_PUSH(context->scratch, &out->triangles, uint8_t) = meshlet_triangles[at];
        meshlet_bounds(mesh->positions, meshlet_vertices, meshlet_triangles, meshlet);
        memcpy(meshlet->lod_center, meshlet->center, sizeof(float) * 3);
        meshlet->lod_radius = meshlet->radius;
    }
    clear_local(&grow->vertices);
    clear_local(&grow->places);
}

/* -------------------------------------------------------------- simplifying */

/* Planes' quadric: the squared distance to them, each weighed by its triangle's area, as ten numbers, and the weight
 * of them all. */
typedef struct quadric {
    double a2, ab, ac, ad, b2, bc, bd, c2, cd, d2, weight;
} quadric;

static void quadric_add_plane(quadric *into, vec3 normal, float distance, float weight)
{
    double a = normal.x, b = normal.y, c = normal.z, d = distance, w = weight;
    into->a2 += w * a * a, into->ab += w * a * b, into->ac += w * a * c, into->ad += w * a * d;
    into->b2 += w * b * b, into->bc += w * b * c, into->bd += w * b * d;
    into->c2 += w * c * c, into->cd += w * c * d, into->d2 += w * d * d, into->weight += w;
}

static void quadric_add(quadric *into, const quadric *other)
{
    into->a2 += other->a2, into->ab += other->ab, into->ac += other->ac, into->ad += other->ad;
    into->b2 += other->b2, into->bc += other->bc, into->bd += other->bd;
    into->c2 += other->c2, into->cd += other->cd, into->d2 += other->d2, into->weight += other->weight;
}

/* The squared distance from the planes, on average by area: however many were added, a distance. */
static double quadric_error(const quadric *held, vec3 at)
{
    double x = at.x, y = at.y, z = at.z;
    double value = held->a2 * x * x + 2 * held->ab * x * y + 2 * held->ac * x * z + 2 * held->ad * x + held->b2 * y * y + 2 * held->bc * y * z +
                   2 * held->bd * y + held->c2 * z * z + 2 * held->cd * z + held->d2;
    return value > 0 && held->weight > 0 ? value / held->weight : 0;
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

/* --------------------------------------------------------------- welding */

/* Which of a mesh's vertices are one corner of its surface: those at one
 * place are one class, and of a class those with the same coordinates on
 * the pictures one wedge. Each is named by its first vertex. */
typedef struct welding {
    uint32_t *place;
    uint32_t *wedge;
} welding;

static uint32_t float_bits(float value)
{
    uint32_t bits;
    if (value == 0) value = 0; /* nought and minus nought are one place */
    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static uint64_t mix_word(uint64_t hash, uint32_t word) { return (hash ^ word) * 0x100000001B3ull; }

/* The first vertex whose `words` are the same as `vertex`'s, through a
 * table of `room` slots, a power of two. */
static uint32_t first_alike(uint32_t *table, uint32_t room, const uint32_t *words, uint32_t word_count, uint32_t vertex)
{
    uint64_t hash = 0xCBF29CE484222325ull;
    for (uint32_t at = 0; at < word_count; at++) hash = mix_word(hash, words[(size_t)vertex * word_count + at]);
    uint32_t slot = (uint32_t)(hash >> 32) & (room - 1);
    for (;;) {
        uint32_t held = table[slot];
        if (held == NOT_LOCAL) return table[slot] = vertex;
        if (memcmp(words + (size_t)held * word_count, words + (size_t)vertex * word_count, sizeof(uint32_t) * word_count) == 0) return held;
        slot = (slot + 1) & (room - 1);
    }
}

static welding weld(import_context *context, const fx_import_mesh *mesh)
{
    enum { PLACE_WORDS = 3, WEDGE_WORDS = 5 };
    uint32_t count = mesh->vertex_count, room = 16;
    while (room < count * 2) room *= 2;
    welding out = { SCRATCH_ARRAY(context, uint32_t, count + 1), SCRATCH_ARRAY(context, uint32_t, count + 1) };
    uint32_t *words = SCRATCH_ARRAY(context, uint32_t, (size_t)count * WEDGE_WORDS + 1);
    uint32_t *table = SCRATCH_ARRAY(context, uint32_t, room);
    memset(table, 0xFF, sizeof(uint32_t) * room);
    for (uint32_t vertex = 0; vertex < count; vertex++)
        for (uint32_t axis = 0; axis < PLACE_WORDS; axis++) words[(size_t)vertex * PLACE_WORDS + axis] = float_bits(mesh->positions[(size_t)vertex * 3 + axis]);
    for (uint32_t vertex = 0; vertex < count; vertex++) out.place[vertex] = first_alike(table, room, words, PLACE_WORDS, vertex);
    memset(table, 0xFF, sizeof(uint32_t) * room);
    for (uint32_t vertex = 0; vertex < count; vertex++) {
        uint32_t *own = words + (size_t)vertex * WEDGE_WORDS;
        own[0] = out.place[vertex];
        own[1] = float_bits(mesh->uv0[(size_t)vertex * 2]), own[2] = float_bits(mesh->uv0[(size_t)vertex * 2 + 1]);
        own[3] = mesh->uv1 != NULL ? float_bits(mesh->uv1[(size_t)vertex * 2]) : 0;
        own[4] = mesh->uv1 != NULL ? float_bits(mesh->uv1[(size_t)vertex * 2 + 1]) : 0;
    }
    for (uint32_t vertex = 0; vertex < count; vertex++) out.wedge[vertex] = first_alike(table, room, words, WEDGE_WORDS, vertex);
    return out;
}

/* ------------------------------------------------------------------ morphs */

/* Each vertex's moves, morph by morph in order: where they start, and which
 * morph and how far each is. */
typedef struct morph_moves {
    uint32_t *first;
    uint32_t *morph;
    float *delta;
} morph_moves;

static morph_moves moves_of(import_context *context, const fx_import_mesh *mesh)
{
    morph_moves out = { SCRATCH_ARRAY(context, uint32_t, mesh->vertex_count + 2), NULL, NULL };
    memset(out.first, 0, sizeof(uint32_t) * (mesh->vertex_count + 2));
    uint32_t total = 0;
    for (uint32_t morph = 0; morph < mesh->morph_count; morph++)
        for (uint32_t at = 0; at < mesh->morphs[morph].delta_count; at++)
            if (mesh->morphs[morph].deltas[at].vertex < mesh->vertex_count) out.first[mesh->morphs[morph].deltas[at].vertex + 2]++, total++;
    for (uint32_t vertex = 0; vertex < mesh->vertex_count; vertex++) out.first[vertex + 2] += out.first[vertex + 1];
    out.morph = SCRATCH_ARRAY(context, uint32_t, total + 1);
    out.delta = SCRATCH_ARRAY(context, float, (size_t)total * 3 + 1);
    for (uint32_t morph = 0; morph < mesh->morph_count; morph++)
        for (uint32_t at = 0; at < mesh->morphs[morph].delta_count; at++) {
            const fx_import_morph_delta *delta = &mesh->morphs[morph].deltas[at];
            if (delta->vertex >= mesh->vertex_count) continue;
            uint32_t slot = out.first[delta->vertex + 1]++;
            out.morph[slot] = morph;
            memcpy(out.delta + (size_t)slot * 3, delta->position, sizeof(float) * 3);
        }
    return out;
}

/* How far apart the morphs move two vertices at most: what a collapse of
 * one onto the other gets wrong while a morph is on. */
static float moved_apart(const morph_moves *moves, uint32_t first, uint32_t second)
{
    uint32_t at = moves->first[first], end = moves->first[first + 1];
    uint32_t other = moves->first[second], other_end = moves->first[second + 1];
    float farthest = 0;
    while (at < end || other < other_end) {
        vec3 apart;
        if (other >= other_end || (at < end && moves->morph[at] < moves->morph[other])) apart = v3_load(moves->delta + (size_t)at++ * 3);
        else if (at >= end || moves->morph[other] < moves->morph[at]) apart = v3_load(moves->delta + (size_t)other++ * 3);
        else apart = v3_sub(v3_load(moves->delta + (size_t)at++ * 3), v3_load(moves->delta + (size_t)other++ * 3));
        farthest = maxf(farthest, v3_length(apart));
    }
    return farthest;
}

/* --------------------------------------------------------- simplifying */

/* A group's vertices, numbered from nought: each one's vertex in the mesh,
 * its class and its wedge (each the group's number of the first of them),
 * the next of its class, and the classes kept where they are. */
typedef struct group_vertices {
    uint32_t count;
    const uint32_t *mesh_vertex;
    uint32_t *class_of;
    uint32_t *wedge_of;
    uint32_t *next_of_class;
    uint8_t *locked;
} group_vertices;

/* How near a triangle is to equilateral, from its corners and their cross product. */
static float shape_of(const vec3 *corners, vec3 cross)
{
    float sides = v3_dot(v3_sub(corners[1], corners[0]), v3_sub(corners[1], corners[0])) +
                  v3_dot(v3_sub(corners[2], corners[1]), v3_sub(corners[2], corners[1])) +
                  v3_dot(v3_sub(corners[0], corners[2]), v3_sub(corners[0], corners[2]));
    return sides > 0 ? 3.4641016f * v3_length(cross) / sides : 0;
}

/* The triangles of `corners` - the group's vertices - collapsed class onto
 * class until there are `target` or no collapse is left that keeps the
 * locked classes, keeps each side of a seam on its side, and turns no
 * triangle over. Returns the triangles left, written over the front of
 * `corners`, and how far the surface moved at most. */
static uint32_t simplify(import_context *context, const fx_import_mesh *mesh, const morph_moves *moves, const group_vertices *group, uint32_t *corners,
                         uint32_t triangle_count, uint32_t target, float *error)
{
    uint32_t count = group->count;
    const uint32_t *mesh_vertex = group->mesh_vertex, *class_of = group->class_of, *wedge_of = group->wedge_of;
    const float *positions = mesh->positions, *normals = mesh->normals;
    quadric *quadrics = SCRATCH_ARRAY(context, quadric, count);
    memset(quadrics, 0, sizeof(quadric) * count);
    for (uint32_t triangle = 0; triangle < triangle_count; triangle++) {
        const uint32_t *corner = corners + triangle * 3;
        vec3 a = v3_load(positions + (size_t)mesh_vertex[corner[0]] * 3), b = v3_load(positions + (size_t)mesh_vertex[corner[1]] * 3),
             c = v3_load(positions + (size_t)mesh_vertex[corner[2]] * 3);
        vec3 cross = v3_cross(v3_sub(b, a), v3_sub(c, a));
        vec3 normal = v3_norm_or(cross, v3(0, 0, 0));
        if (normal.x == 0 && normal.y == 0 && normal.z == 0) continue;
        for (uint32_t at = 0; at < 3; at++) quadric_add_plane(&quadrics[class_of[corner[at]]], normal, -v3_dot(normal, a), v3_length(cross));
    }
    /* Where each vertex goes, whether its class is gone, how far morphs have it wrong already. */
    uint32_t *remap = SCRATCH_ARRAY(context, uint32_t, count);
    for (uint32_t vertex = 0; vertex < count; vertex++) remap[vertex] = vertex;
    uint8_t *gone = SCRATCH_ARRAY(context, uint8_t, count);
    memset(gone, 0, count);
    float *morph_error = SCRATCH_ARRAY(context, float, count);
    memset(morph_error, 0, sizeof(float) * count);
    uint8_t *touched = SCRATCH_ARRAY(context, uint8_t, count);
    uint32_t *first = SCRATCH_ARRAY(context, uint32_t, count + 1);
    uint32_t *adjacent = SCRATCH_ARRAY(context, uint32_t, (size_t)triangle_count * 3 + 1);
    /* Each edge either way, from the side whose first end is the lower: at
     * most two sides of a triangle. */
    collapse *edge_room = SCRATCH_ARRAY(context, collapse, (size_t)triangle_count * 4 + 1);
    collapse *spare = SCRATCH_ARRAY(context, collapse, (size_t)triangle_count * 4 + 1);
    float worst = 0;
    uint32_t alive = triangle_count;
    for (uint32_t pass = 0; pass < 32 && alive > target; pass++) {
        /* Each class's triangles as they are now. */
        memset(first, 0, sizeof(uint32_t) * (count + 1));
        for (uint32_t at = 0; at < alive * 3; at++) first[class_of[corners[at]] + 1]++;
        for (uint32_t vertex = 0; vertex < count; vertex++) first[vertex + 1] += first[vertex];
        for (uint32_t at = 0; at < alive * 3; at++) adjacent[first[class_of[corners[at]]]++] = at / 3;
        for (uint32_t vertex = count; vertex > 0; vertex--) first[vertex] = first[vertex - 1];
        first[0] = 0;
        uint32_t edge_count = 0;
        for (uint32_t triangle = 0; triangle < alive; triangle++)
            for (uint32_t side = 0; side < 3; side++) {
                uint32_t a = class_of[corners[triangle * 3 + side]], b = class_of[corners[triangle * 3 + (side + 1) % 3]];
                if (a >= b) continue;
                float apart = moves != NULL ? moved_apart(moves, mesh_vertex[a], mesh_vertex[b]) : 0;
                for (uint32_t way = 0; way < 2; way++) {
                    uint32_t from = way == 0 ? a : b, to = way == 0 ? b : a;
                    if (group->locked[from]) continue;
                    quadric both = quadrics[from];
                    quadric_add(&both, &quadrics[to]);
                    float moved = sqrtf((float)quadric_error(&both, v3_load(positions + (size_t)mesh_vertex[to] * 3)));
                    edge_room[edge_count++] = (collapse){ from, to, moved + maxf(apart, maxf(morph_error[from], morph_error[to])) };
                }
            }
        if (edge_count == 0) break;
        collapse *edges = sort_collapses(edge_room, spare, edge_count);
        memset(touched, 0, count);
        uint32_t budget = (alive - target) / 2 + 1, made = 0;
        for (uint32_t at = 0; at < edge_count && made < budget; at++) {
            collapse *edge = &edges[at];
            uint32_t from = edge->from, to = edge->to;
            if (touched[from] || touched[to] || gone[from] || gone[to]) continue;
            /* Each side of a seam at `from` goes to the side the triangles on the edge take it to. */
            uint32_t sides_from[MAX_WEDGES], sides_to[MAX_WEDGES], side_count = 0;
            bool fits = true;
            for (uint32_t near = first[from]; near < first[from + 1] && fits; near++) {
                const uint32_t *corner = corners + adjacent[near] * 3;
                uint32_t own = NOT_LOCAL, far = NOT_LOCAL;
                for (uint32_t c = 0; c < 3; c++) {
                    if (class_of[corner[c]] == from) own = wedge_of[corner[c]];
                    if (class_of[corner[c]] == to) far = wedge_of[corner[c]];
                }
                uint32_t side = 0;
                while (side < side_count && sides_from[side] != own) side++;
                if (side == side_count) {
                    if (side_count == MAX_WEDGES) fits = false;
                    else sides_from[side_count] = own, sides_to[side_count++] = NOT_LOCAL;
                }
                if (!fits || far == NOT_LOCAL) continue;
                if (sides_to[side] == NOT_LOCAL) sides_to[side] = far;
                else if (sides_to[side] != far) fits = false;
            }
            for (uint32_t side = 0; side < side_count && fits; side++) fits = sides_to[side] != NOT_LOCAL;
            if (!fits) continue;
            /* No triangle of `from` may turn over, fold flat or thin to a sliver. */
            vec3 target_place = v3_load(positions + (size_t)mesh_vertex[to] * 3);
            bool flips = false;
            for (uint32_t near = first[from]; near < first[from + 1] && !flips; near++) {
                const uint32_t *corner = corners + adjacent[near] * 3;
                if (class_of[corner[0]] == to || class_of[corner[1]] == to || class_of[corner[2]] == to) continue;
                vec3 places[3], moved[3];
                for (uint32_t c = 0; c < 3; c++) {
                    places[c] = v3_load(positions + (size_t)mesh_vertex[corner[c]] * 3);
                    moved[c] = class_of[corner[c]] == from ? target_place : places[c];
                }
                vec3 before = v3_cross(v3_sub(places[1], places[0]), v3_sub(places[2], places[0]));
                vec3 after = v3_cross(v3_sub(moved[1], moved[0]), v3_sub(moved[2], moved[0]));
                flips = v3_dot(before, after) <= 0.25f * v3_length(before) * v3_length(after);
                float shape_after = shape_of(moved, after);
                flips = flips || (shape_after < THINNEST && shape_after < shape_of(places, before));
            }
            if (flips) continue;
            /* Each vertex of `from` onto a vertex of `to` on its side. */
            for (uint32_t vertex = from; vertex != NOT_LOCAL; vertex = group->next_of_class[vertex]) {
                uint32_t side = 0;
                while (side < side_count && sides_from[side] != wedge_of[vertex]) side++;
                if (side < side_count) remap[vertex] = sides_to[side];
            }
            gone[from] = 1;
            quadric_add(&quadrics[to], &quadrics[from]);
            float apart = moves != NULL ? moved_apart(moves, mesh_vertex[from], mesh_vertex[to]) : 0;
            morph_error[to] = maxf(apart, maxf(morph_error[from], morph_error[to]));
            /* What the triangles of both touch stays as it is for this pass. */
            for (uint32_t near = first[from]; near < first[from + 1]; near++)
                for (uint32_t c = 0; c < 3; c++) touched[class_of[corners[adjacent[near] * 3 + c]]] = 1;
            for (uint32_t near = first[to]; near < first[to + 1]; near++)
                for (uint32_t c = 0; c < 3; c++) touched[class_of[corners[adjacent[near] * 3 + c]]] = 1;
            worst = maxf(worst, edge->error);
            /* Each collapse takes about two triangles. */
            made++;
        }
        if (made == 0) break;
        /* The triangles again, without those that fell flat. */
        uint32_t kept = 0;
        for (uint32_t triangle = 0; triangle < alive; triangle++) {
            uint32_t a = remap[corners[triangle * 3]], b = remap[corners[triangle * 3 + 1]], c = remap[corners[triangle * 3 + 2]];
            if (class_of[a] == class_of[b] || class_of[b] == class_of[c] || class_of[a] == class_of[c]) continue;
            corners[kept * 3] = a, corners[kept * 3 + 1] = b, corners[kept * 3 + 2] = c;
            kept++;
        }
        alive = kept;
    }
    /* Each corner takes the vertex of its wedge whose normal is nearest its triangle's face. */
    for (uint32_t triangle = 0; triangle < alive; triangle++) {
        uint32_t *corner = corners + triangle * 3;
        vec3 a = v3_load(positions + (size_t)mesh_vertex[corner[0]] * 3), b = v3_load(positions + (size_t)mesh_vertex[corner[1]] * 3),
             c = v3_load(positions + (size_t)mesh_vertex[corner[2]] * 3);
        vec3 face = v3_norm_or(v3_cross(v3_sub(b, a), v3_sub(c, a)), v3(0, 0, 0));
        for (uint32_t at = 0; at < 3; at++) {
            uint32_t wedge = wedge_of[corner[at]], nearest_vertex = corner[at];
            float nearest = -FLT_MAX;
            for (uint32_t other = class_of[corner[at]]; other != NOT_LOCAL; other = group->next_of_class[other]) {
                if (wedge_of[other] != wedge) continue;
                float along = v3_dot(face, v3_load(normals + (size_t)mesh_vertex[other] * 3));
                if (along > nearest) nearest = along, nearest_vertex = other;
            }
            corner[at] = nearest_vertex;
        }
    }
    *error = worst;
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

static int by_word(const void *first, const void *second)
{
    uint64_t a = *(const uint64_t *)first, b = *(const uint64_t *)second;
    return a < b ? -1 : a > b ? 1 : 0;
}

/* Groups meshlets that hold together, so that little of each group is border and kept: each is started at the first
 * left in order and grown by the one sharing the most places with it (the first in order of those that share as many,
 * or the first left where none does) until there are triangles enough to halve. order comes back group by group, the
 * groups' sizes in sizes; the number of groups is returned. */
static uint32_t group_by_places(import_context *context, const fx_import_meshlet *meshlets, const uint32_t *meshlet_vertices,
                                const uint32_t *place, ordered *order, uint32_t count, uint32_t *sizes)
{
    /* Each meshlet's places, sorted, so that the meshlets meeting at a place are side by side. */
    uint32_t corner_total = 0;
    for (uint32_t at = 0; at < count; at++) corner_total += meshlets[order[at].meshlet].vertex_count;
    uint64_t *corners = SCRATCH_ARRAY(context, uint64_t, corner_total + 1);
    uint32_t written = 0;
    for (uint32_t at = 0; at < count; at++) {
        const fx_import_meshlet *meshlet = &meshlets[order[at].meshlet];
        for (uint32_t vertex = 0; vertex < meshlet->vertex_count; vertex++)
            corners[written++] = (uint64_t)place[meshlet_vertices[meshlet->vertex_offset + vertex]] << 32 | at;
    }
    qsort(corners, written, sizeof(uint64_t), by_word);
    /* Every two meshlets meeting at a place, each way, once for each place they share. */
    list pairs = { 0 };
    uint32_t *meeting = SCRATCH_ARRAY(context, uint32_t, PLACE_MEETS);
    for (uint32_t first = 0, last; first < written; first = last) {
        uint32_t meets = 0;
        for (last = first; last < written && corners[last] >> 32 == corners[first] >> 32; last++) {
            uint32_t meshlet = (uint32_t)corners[last];
            if (meets > 0 && meeting[meets - 1] == meshlet) continue;
            if (meets < PLACE_MEETS) meeting[meets] = meshlet;
            meets++;
        }
        if (meets > PLACE_MEETS) continue;
        for (uint32_t one = 0; one < meets; one++)
            for (uint32_t other = 0; other < meets; other++)
                if (one != other) *LIST_PUSH(context->scratch, &pairs, uint64_t) = (uint64_t)meeting[one] << 32 | meeting[other];
    }
    /* Each meshlet's neighbours and how many places it shares with each: a run of the sorted pairs. */
    uint64_t *pair = LIST_AT(pairs, uint64_t);
    qsort(pair, pairs.count, sizeof(uint64_t), by_word);
    uint32_t *starts = SCRATCH_ARRAY(context, uint32_t, count + 1);
    uint32_t *neighbour = SCRATCH_ARRAY(context, uint32_t, pairs.count + 1);
    uint32_t *shared = SCRATCH_ARRAY(context, uint32_t, pairs.count + 1);
    memset(starts, 0, sizeof(uint32_t) * (count + 1));
    uint32_t unique = 0;
    for (uint32_t at = 0; at < pairs.count; at++) {
        if (at > 0 && pair[at] == pair[at - 1]) {
            shared[unique - 1]++;
            continue;
        }
        neighbour[unique] = (uint32_t)pair[at];
        shared[unique++] = 1;
        starts[(pair[at] >> 32) + 1]++;
    }
    for (uint32_t at = 0; at < count; at++) starts[at + 1] += starts[at];

    uint32_t *score = SCRATCH_ARRAY(context, uint32_t, count);
    uint8_t *taken = SCRATCH_ARRAY(context, uint8_t, count);
    uint32_t *candidates = SCRATCH_ARRAY(context, uint32_t, count);
    ordered *grouped = SCRATCH_ARRAY(context, ordered, count);
    memset(score, 0, sizeof(uint32_t) * count);
    memset(taken, 0, count);
    uint32_t group_count = 0, placed = 0, first_left = 0;
    while (placed < count) {
        while (taken[first_left]) first_left++;
        uint32_t member = first_left, members = 0, triangles = 0, candidate_count = 0;
        for (;;) {
            taken[member] = 1;
            grouped[placed++] = order[member];
            members++;
            triangles += meshlets[order[member].meshlet].triangle_count;
            if (members >= GROUP_MOST || triangles > GROUP_TRIANGLES || placed == count) break;
            for (uint32_t at = starts[member]; at < starts[member + 1]; at++) {
                uint32_t near = neighbour[at];
                if (taken[near]) continue;
                if (score[near] == 0) candidates[candidate_count++] = near;
                score[near] += shared[at];
            }
            uint32_t best = UINT32_MAX;
            for (uint32_t at = 0; at < candidate_count; at++) {
                uint32_t near = candidates[at];
                if (!taken[near] && (best == UINT32_MAX || score[near] > score[best] || (score[near] == score[best] && near < best))) best = near;
            }
            if (best == UINT32_MAX) {
                while (taken[first_left]) first_left++;
                best = first_left;
            }
            member = best;
        }
        for (uint32_t at = 0; at < candidate_count; at++) score[candidates[at]] = 0;
        sizes[group_count++] = members;
    }
    memcpy(order, grouped, sizeof(ordered) * count);
    return group_count;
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
    welding welded = weld(context, mesh);
    growing grow = { { SCRATCH_ARRAY(context, uint32_t, mesh->vertex_count + 1), { 0 } },
                     { SCRATCH_ARRAY(context, uint32_t, mesh->vertex_count + 1), { 0 } }, welded.place };
    memset(grow.vertices.local_of, 0xFF, sizeof(uint32_t) * (mesh->vertex_count + 1));
    memset(grow.places.local_of, 0xFF, sizeof(uint32_t) * (mesh->vertex_count + 1));
    local_vertices *map = &grow.vertices;
    bool levels = cluster_lod;
    const uint32_t *parts = levels ? parts_of(context, mesh) : NULL;
    morph_moves moves = { NULL, NULL, NULL };
    uint32_t *class_local = NULL, *wedge_local = NULL;
    if (levels) {
        if (mesh->morph_count > 0) moves = moves_of(context, mesh);
        class_local = SCRATCH_ARRAY(context, uint32_t, mesh->vertex_count + 1);
        wedge_local = SCRATCH_ARRAY(context, uint32_t, mesh->vertex_count + 1);
        memset(class_local, 0xFF, sizeof(uint32_t) * (mesh->vertex_count + 1));
        memset(wedge_local, 0xFF, sizeof(uint32_t) * (mesh->vertex_count + 1));
    }
    uint32_t level_count = 1;

    for (uint32_t surface = 0; surface < mesh->surface_count; surface++) {
        const fx_import_surface *run = &mesh->surfaces[surface];
        uint32_t level_start = out.meshlets.count;
        grow_meshlets(context, mesh, &grow, mesh->indices + run->first_index, run->index_count / 3, surface, 0, &out);
        uint32_t level = 0;
        /* The meshlets to group: those made last, and those of a group that could not be simplified enough, which are
         * tried again among them, grouped otherwise. */
        list pending = { 0 };
        for (uint32_t at = level_start; at < out.meshlets.count; at++) *LIST_PUSH(context->scratch, &pending, uint32_t) = at;
        /* Coarser and coarser, while there is more than one meshlet to group. */
        while (levels && level + 1 < MAX_LEVELS) {
            uint32_t count = pending.count;
            if (count <= 1) break;
            /* Each pending meshlet's index, and its tries by its index. */
            uint32_t *grouping = LIST_AT(pending, uint32_t);
            uint32_t made_before = out.meshlets.count;
            uint8_t *tries = SCRATCH_ARRAY(context, uint8_t, made_before);
            for (uint32_t at = 0; at < count; at++) {
                tries[grouping[at] & ((1u << TRIES_SHIFT) - 1)] = (uint8_t)(grouping[at] >> TRIES_SHIFT);
                grouping[at] &= (1u << TRIES_SHIFT) - 1;
            }
            list next = { 0 };
            ordered *order = SCRATCH_ARRAY(context, ordered, count);
            fx_import_meshlet *meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
            vec3 low = v3(FLT_MAX, FLT_MAX, FLT_MAX), high = v3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
            for (uint32_t at = 0; at < count; at++) {
                vec3 center = v3_load(meshlets[grouping[at]].center);
                low = v3_min(low, center), high = v3_max(high, center);
            }
            vec3 extent = v3_sub(high, low);
            float largest = maxf(extent.x, maxf(extent.y, extent.z));
            float scale = largest > 0 ? 2097151.0f / largest : 0;
            for (uint32_t at = 0; at < count; at++) {
                vec3 place = v3_scale(v3_sub(v3_load(meshlets[grouping[at]].center), low), scale);
                order[at].key = spread_bits((uint32_t)place.x) | spread_bits((uint32_t)place.y) << 1 | spread_bits((uint32_t)place.z) << 2;
                order[at].meshlet = grouping[at];
            }
            qsort(order, count, sizeof(ordered), by_key);
            /* Groups with triangles enough to halve: a mesh written flat has small meshlets. */
            uint32_t *sizes = SCRATCH_ARRAY(context, uint32_t, count);
            uint32_t group_total = group_by_places(context, meshlets, LIST_AT(out.vertices, uint32_t), welded.place, order, count, sizes);
            bool coarser = false;
            for (uint32_t which = 0, start = 0, members = 0; which < group_total; start += members, which++) {
                members = sizes[which];
                uint32_t triangle_total = 0;
                meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
                for (uint32_t at = 0; at < members; at++) triangle_total += meshlets[order[start + at].meshlet].triangle_count;
                /* The group's triangles, as mesh vertices; its sphere and error round its meshlets'. */
                float group_error = 0, group_center[3], group_radius;
                memcpy(group_center, meshlets[order[start].meshlet].lod_center, sizeof group_center);
                group_radius = meshlets[order[start].meshlet].lod_radius;
                for (uint32_t at = 0; at < members; at++) {
                    const fx_import_meshlet *member = &meshlets[order[start + at].meshlet];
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
                /* Locally, by class: what is kept fixed is the group's border and where two parts meet. */
                for (uint32_t at = 0; at < written; at++) corners[at] = make_local(context, map, corners[at]);
                uint32_t local_count = map->touched.count;
                const uint32_t *mesh_vertex = LIST_AT(map->touched, uint32_t);
                group_vertices local = { local_count, mesh_vertex, SCRATCH_ARRAY(context, uint32_t, local_count + 1),
                                         SCRATCH_ARRAY(context, uint32_t, local_count + 1), SCRATCH_ARRAY(context, uint32_t, local_count + 1),
                                         SCRATCH_ARRAY(context, uint8_t, local_count + 1) };
                memset(local.locked, 0, local_count + 1);
                uint32_t *last_of_class = SCRATCH_ARRAY(context, uint32_t, local_count + 1);
                for (uint32_t vertex = 0; vertex < local_count; vertex++) {
                    uint32_t place = welded.place[mesh_vertex[vertex]], wedge = welded.wedge[mesh_vertex[vertex]];
                    if (class_local[place] == NOT_LOCAL) class_local[place] = vertex;
                    if (wedge_local[wedge] == NOT_LOCAL) wedge_local[wedge] = vertex;
                    local.class_of[vertex] = class_local[place];
                    local.wedge_of[vertex] = wedge_local[wedge];
                    local.next_of_class[vertex] = NOT_LOCAL;
                    if (local.class_of[vertex] != vertex) local.next_of_class[last_of_class[local.class_of[vertex]]] = vertex;
                    last_of_class[local.class_of[vertex]] = vertex;
                }
                for (uint32_t vertex = 0; vertex < local_count; vertex++)
                    class_local[welded.place[mesh_vertex[vertex]]] = wedge_local[welded.wedge[mesh_vertex[vertex]]] = NOT_LOCAL;
                /* An edge of two classes used by other than two triangles is a border, or where the surface is not
                 * one sheet: its two ends are kept. */
                uint32_t edge_room = 16;
                while (edge_room < written * 2) edge_room *= 2;
                uint64_t *edge_keys = SCRATCH_ARRAY(context, uint64_t, edge_room);
                uint32_t *edge_uses = SCRATCH_ARRAY(context, uint32_t, edge_room);
                memset(edge_keys, 0xFF, sizeof(uint64_t) * edge_room);
                for (uint32_t at = 0; at < written; at++) {
                    uint32_t a = local.class_of[corners[at]], b = local.class_of[corners[at - at % 3 + (at % 3 + 1) % 3]];
                    uint64_t key = a < b ? (uint64_t)a << 32 | b : (uint64_t)b << 32 | a;
                    uint32_t slot = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (edge_room - 1);
                    while (edge_keys[slot] != UINT64_MAX && edge_keys[slot] != key) slot = (slot + 1) & (edge_room - 1);
                    if (edge_keys[slot] == UINT64_MAX) {
                        edge_keys[slot] = key;
                        edge_uses[slot] = 0;
                    }
                    edge_uses[slot]++;
                    if (parts != NULL && parts[mesh_vertex[a]] != parts[mesh_vertex[b]]) local.locked[a] = local.locked[b] = 1;
                }
                for (uint32_t slot = 0; slot < edge_room; slot++)
                    if (edge_keys[slot] != UINT64_MAX && edge_uses[slot] != 2) local.locked[edge_keys[slot] >> 32] = local.locked[edge_keys[slot] & 0xFFFFFFFF] = 1;
                uint32_t triangle_count = written / 3;
                float simplified_error = 0;
                uint32_t left = simplify(context, mesh, moves.first != NULL ? &moves : NULL, &local, corners, triangle_count, triangle_count / 2, &simplified_error);
                for (uint32_t at = 0; at < left * 3; at++) corners[at] = mesh_vertex[corners[at]];
                clear_local(map);
                if ((float)left > MOST_KEPT * (float)triangle_count || left == 0) {
                    for (uint32_t at = 0; at < members; at++) {
                        uint32_t member = order[start + at].meshlet, tried = tries[member] + 1u;
                        if (tried < MOST_TRIES) *LIST_PUSH(context->scratch, &next, uint32_t) = member | tried << TRIES_SHIFT;
                    }
                    continue;
                }

                fx_import_meshlet_group *group = LIST_PUSH(context->scratch, &groups, fx_import_meshlet_group);
                uint32_t group_index = groups.count - 1;
                group->level = level;
                group->first_meshlet = 0;
                group->meshlet_count = members;
                memcpy(group->center, group_center, sizeof group_center);
                group->radius = group_radius;
                /* An error that grows from each level to the next, so one of each overlap is drawn. */
                float error = maxf(group_error + simplified_error, nextafterf(group_error, FLT_MAX));
                group->error = error;
                meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
                for (uint32_t at = 0; at < members; at++) {
                    fx_import_meshlet *member = &meshlets[order[start + at].meshlet];
                    member->group = group_index;
                    member->parent_error = error;
                    memcpy(member->parent_center, group_center, sizeof group_center);
                    member->parent_radius = group_radius;
                }
                uint32_t made_from = out.meshlets.count;
                grow_meshlets(context, mesh, &grow, corners, left, surface, level + 1, &out);
                meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
                for (uint32_t at = made_from; at < out.meshlets.count; at++) {
                    *LIST_PUSH(context->scratch, &next, uint32_t) = at;
                    meshlets[at].source = group_index;
                    meshlets[at].lod_error = error;
                    memcpy(meshlets[at].lod_center, group_center, sizeof group_center);
                    meshlets[at].lod_radius = group_radius;
                }
                coarser = true;
            }
            pending = next;
            if (!coarser) break;
            level++;
            level_count = max_u32(level_count, level + 1);
        }
        /* The meshlets nothing replaces, the coarsest and those no group of theirs could simplify: a group of their own. */
        uint32_t end = out.meshlets.count;
        fx_import_meshlet *meshlets = LIST_AT(out.meshlets, fx_import_meshlet);
        uint32_t loose = 0;
        for (uint32_t at = level_start; at < end; at++) loose += meshlets[at].group == NOT_LOCAL;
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
                if (member->group != NOT_LOCAL) continue;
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
