/* SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef FLUXION_IMPORT_H
#define FLUXION_IMPORT_H

/* Fluxion Import: models read into plain data. glTF 2.0 (.gltf and .glb),
 * VRM 0.x and 1.0 (.vrm), VRM animations (.vrma) and FBX 7.x (binary and
 * ASCII) all come out as one scene: nodes, meshes, materials, pictures,
 * skins, animations, cameras and lights, and for an avatar its VRM data.
 * Every scene is laid out as glTF lays one out - +Y up, +Z forward, metres,
 * right-handed - whatever the file was.
 *
 * What is made at import, as fx_import_options.flags asks:
 * - meshlets (at most 64 vertices and 124 triangles), each with a bounding
 *   sphere and a normal cone, and the cluster LOD hierarchy over them;
 * - toon data: outline normals smoothed across seams, which surfaces are a
 *   face, a face's details and hair, the head's ellipsoid and the face
 *   normals smoothed round it;
 * - pictures decoded and compressed into BC7 (colour and data), BC5
 *   (normals) and BC6H (light past one), with their mip chains.
 *
 * Reading is in pieces so a loader can share them out: fx_import_read
 * reads the file and builds its meshes; fx_import_process_mesh and
 * fx_import_process_image make what is made at import for one mesh or one
 * picture, and may run on any thread at once for different ones. With the
 * flags set in fx_import_read's options they are all done there.
 *
 * Everything in a scene is read-only and lives until fx_import_free, but a
 * picture's bytes, which fx_import_release_image gives back once taken. */

#include <stddef.h>
#include <stdint.h>

#include "fluxion_basics.h"

#if !defined(FX_IMPORT_SHARED)
# define FX_IMPORT_API
#elif defined(FX_IMPORT_BUILD)
# define FX_IMPORT_API FX_EXPORT
#else
# define FX_IMPORT_API FX_IMPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define FX_IMPORT_ABI_VERSION 1

/* ------------------------------------------------------------------ status */

/* The numbers are part of the ABI: new ones are added at the end. */
typedef enum fx_import_status {
    FX_IMPORT_OK = 0,
    FX_IMPORT_BAD_MODEL = 1,         /* a broken container, a document that does not read, a number past what it names */
    FX_IMPORT_UNSUPPORTED_MODEL = 2, /* glTF of another version, an extension it needs that is not read, FBX before 7 */
    FX_IMPORT_OUT_OF_MEMORY = 3,
    FX_IMPORT_INVALID_ARGUMENT = 4,
    FX_IMPORT_UNKNOWN_FORMAT = 5     /* neither glTF nor FBX */
} fx_import_status;

typedef enum fx_import_source {
    FX_IMPORT_SOURCE_GLTF = 0,       /* a .gltf's JSON */
    FX_IMPORT_SOURCE_GLB = 1,        /* .glb, .vrm, .vrma */
    FX_IMPORT_SOURCE_FBX_BINARY = 2,
    FX_IMPORT_SOURCE_FBX_ASCII = 3,
    FX_IMPORT_SOURCE_MESH = 4        /* a mesh made in code, by fx_import_mesh_scene */
} fx_import_source;

/* ----------------------------------------------------------------- options */

typedef enum fx_import_flag {
    FX_IMPORT_MESHLETS = 1u << 0,          /* every mesh cut into meshlets */
    FX_IMPORT_CLUSTER_LOD = 1u << 1,       /* and their hierarchy of coarser levels (implies meshlets) */
    FX_IMPORT_TOON = 1u << 2,              /* outline normals, face and hair, the head's ellipsoid */
    FX_IMPORT_DECODE_IMAGES = 1u << 3,     /* every picture decoded into RGBA */
    FX_IMPORT_COMPRESS_IMAGES = 1u << 4,   /* and compressed to BC with its mips (implies decoding) */
    FX_IMPORT_FETCH_IMAGES = 1u << 5,      /* a picture beside the file read through fetch; else only its uri is kept */
    FX_IMPORT_KEEP_IMAGE_PIXELS = 1u << 6, /* the decoded RGBA kept beside what it was compressed to */
    /* The bytes given to fx_import_read outlive the scene: a picture inside
     * the file points into them rather than being copied. */
    FX_IMPORT_BORROW_BYTES = 1u << 7
} fx_import_flag;

/* Reads a file the model names - a .gltf's buffer or picture, an FBX's
 * texture - by the uri or path it gives, as written there. Returns the
 * bytes, which stay the caller's until release is called with them, or
 * NULL for none. */
typedef const uint8_t *(*fx_import_fetch_fn)(void *context, const char *uri, size_t *size);
typedef void (*fx_import_release_fn)(void *context, const uint8_t *bytes, size_t size);

typedef struct fx_import_options {
    uint32_t flags;               /* fx_import_flag */
    /* Multiplies every length, after the file's own unit is made metres:
     * 0.01 for a model made in centimetres that says it is in metres. */
    float scale;
    /* The longest side a compressed picture is kept at, halved until it
     * fits; 0 keeps its own. */
    uint32_t max_image_size;
    fx_import_fetch_fn fetch;
    fx_import_release_fn release;
    void *fetch_context;
} fx_import_options;

/* Default: every flag but FETCH_IMAGES and KEEP_IMAGE_PIXELS, scale 1, no
 * size limit, no fetch. */
FX_IMPORT_API fx_import_options fx_import_default_options(void);

/* ----------------------------------------------------------------- basics */

#define FX_IMPORT_NONE (-1)

/* A picture as a material reads it: which picture, which of the mesh's
 * coordinate sets, and how they are moved first (KHR_texture_transform). */
typedef struct fx_import_texture_ref {
    int32_t image;          /* into fx_import_scene.images, or FX_IMPORT_NONE */
    uint32_t uv_set;
    float offset[2];
    float scale[2];
    float rotation;         /* radians */
    uint32_t sampler;       /* fx_import_sampler_flag */
} fx_import_texture_ref;

typedef enum fx_import_sampler_flag {
    FX_IMPORT_SAMPLER_MAG_NEAREST = 1u << 0,
    FX_IMPORT_SAMPLER_MIN_NEAREST = 1u << 1,
    FX_IMPORT_SAMPLER_NO_MIPS = 1u << 2,
    FX_IMPORT_SAMPLER_CLAMP_U = 1u << 3,
    FX_IMPORT_SAMPLER_CLAMP_V = 1u << 4,
    FX_IMPORT_SAMPLER_MIRROR_U = 1u << 5,
    FX_IMPORT_SAMPLER_MIRROR_V = 1u << 6
} fx_import_sampler_flag;

/* ------------------------------------------------------------------ nodes */

typedef struct fx_import_node {
    const char *name;
    int32_t parent;               /* or FX_IMPORT_NONE */
    uint32_t child_count;
    const uint32_t *children;
    float translation[3];
    float rotation[4];            /* x, y, z, w */
    float scale[3];
    int32_t mesh;                 /* each FX_IMPORT_NONE where it has none */
    int32_t skin;
    int32_t camera;
    int32_t light;
    uint32_t weight_count;        /* its mesh's morphs' weights, where it gives its own */
    const float *weights;
    const char *extras;           /* its extras and extensions as JSON text, or NULL */
} fx_import_node;

/* ------------------------------------------------------------------ meshes */

typedef enum fx_import_toon_part {
    FX_IMPORT_TOON_PART_NONE = 0,
    FX_IMPORT_TOON_PART_FACE = 1,         /* the face's skin: smoothed round the head */
    FX_IMPORT_TOON_PART_FACE_DETAIL = 2,  /* eyes, brows, lashes, mouth */
    FX_IMPORT_TOON_PART_HAIR = 3,
    FX_IMPORT_TOON_PART_BODY = 4
} fx_import_toon_part;

/* A run of the mesh's indices drawn with one material. */
typedef struct fx_import_surface {
    uint32_t first_index;
    uint32_t index_count;
    int32_t material;             /* or FX_IMPORT_NONE */
    uint32_t toon_part;           /* fx_import_toon_part, once toon data is made */
} fx_import_surface;

/* How far a morph moves one vertex at a weight of one. */
typedef struct fx_import_morph_delta {
    uint32_t vertex;
    float position[3];
    float normal[3];
} fx_import_morph_delta;

typedef struct fx_import_morph {
    const char *name;
    float weight;                 /* the weight the file draws it at */
    uint32_t delta_count;
    const fx_import_morph_delta *deltas; /* the vertices it moves, each once */
} fx_import_morph;

/* At most FX_IMPORT_MESHLET_VERTICES vertices and FX_IMPORT_MESHLET_TRIANGLES
 * triangles of one surface. Its triangles' corners are bytes, three a
 * triangle, into its run of fx_import_mesh.meshlet_vertices, which are
 * indices of the mesh's vertices.
 *
 * Cluster LOD: the meshlets of every level are in one list, level 0 the
 * mesh itself. A meshlet was simplified from the group `source` (none for
 * level 0), whose error and sphere are its lod_error, lod_center and
 * lod_radius, and is in the group `group`, whose error and sphere are its
 * parent_error, parent_center and parent_radius. A frame draws a meshlet
 * where its lod_error is small enough on screen and its parent_error is
 * not; a group nothing coarser was made from has an error of FLT_MAX. An
 * error is a distance in the mesh's units: how far, on average by area, the
 * simplified surface may be from the one it replaces. A group whose
 * triangles would not simplify enough is not kept; its meshlets are grouped
 * again with others at a later level, so a group's level may be above its
 * meshlets'.
 * Errors grow from a group to every group made from it, and each group's
 * sphere holds those of the groups it was made from, so exactly one of
 * each overlapping set is drawn, however near each part of it is.
 *
 * A renderer that streams the groups draws a meshlet where its group is
 * loaded and its error too large on screen, and its source is not loaded
 * or its error small enough; loading a group only once every group made
 * from it is loaded keeps that one of each overlap too. */
#define FX_IMPORT_MESHLET_VERTICES 64
#define FX_IMPORT_MESHLET_TRIANGLES 124
/* A level-0 meshlet's source: no group. */
#define FX_IMPORT_NO_GROUP 0xFFFFFFFFu

typedef struct fx_import_meshlet {
    uint32_t vertex_offset;       /* into meshlet_vertices */
    uint32_t triangle_offset;     /* into meshlet_triangles, in bytes: three a triangle */
    uint32_t vertex_count;
    uint32_t triangle_count;
    uint32_t surface;
    uint32_t level;
    uint32_t group;               /* into fx_import_mesh.meshlet_groups */
    uint32_t source;              /* the group it was simplified from, or FX_IMPORT_NO_GROUP */
    float center[3];              /* its own triangles' bounding sphere */
    float radius;
    /* Its triangles all face away from an eye where
     * dot(normalize(cone_apex - eye), cone_axis) >= cone_cutoff; a cutoff
     * of 1 for triangles that face too many ways to tell. */
    float cone_axis[3];
    float cone_cutoff;
    float cone_apex[3];
    float lod_error;
    float lod_center[3];
    float lod_radius;
    float parent_center[3];
    float parent_radius;
    float parent_error;
    float padding[3];
} fx_import_meshlet;

/* Meshlets simplified together: what a cluster LOD page streams. Its level
 * is the round it was simplified in, at or above each of its meshlets'. */
typedef struct fx_import_meshlet_group {
    uint32_t first_meshlet;
    uint32_t meshlet_count;
    uint32_t level;
    float error;
    float center[3];
    float radius;
} fx_import_meshlet_group;

/* Arrays of vertex_count items each; NULL for one the mesh has not. Every
 * mesh has positions, normals, tangents and its first coordinates. */
typedef struct fx_import_mesh {
    const char *name;
    uint32_t vertex_count;
    uint32_t index_count;
    uint32_t surface_count;
    uint32_t morph_count;
    const float *positions;       /* 3 a vertex */
    const float *normals;         /* 3 */
    const float *tangents;        /* 4: the last 1 or -1, how the bitangent turns */
    const float *uv0;             /* 2 */
    const float *uv1;             /* 2, or NULL */
    const float *colors;          /* 4, linear, or NULL */
    const uint16_t *joints;       /* 4, into the skin's joints, or NULL for a mesh no skin bends */
    const float *weights;         /* 4, summing to one */
    const uint32_t *indices;      /* three a triangle */
    const fx_import_surface *surfaces;
    const fx_import_morph *morphs;
    float bounds_min[3];
    float bounds_max[3];
    /* Made at import. */
    uint32_t meshlet_count;
    uint32_t meshlet_vertex_count;
    uint32_t meshlet_triangle_count; /* triangles: three bytes each */
    uint32_t meshlet_group_count;
    uint32_t lod_level_count;
    uint32_t reserved;
    const fx_import_meshlet *meshlets;
    const uint32_t *meshlet_vertices;
    const uint8_t *meshlet_triangles;
    const fx_import_meshlet_group *meshlet_groups;
    const float *outline_normals; /* 3: smoothed across seams, for inverted-hull outlines; or NULL */
    const float *face_normals;    /* 3: round the head's ellipsoid on the face's vertices, the normal elsewhere; or NULL */
    const char *extras;
} fx_import_mesh;

/* --------------------------------------------------------------- materials */

typedef enum fx_import_alpha_mode {
    FX_IMPORT_ALPHA_OPAQUE = 0,
    FX_IMPORT_ALPHA_MASK = 1,
    FX_IMPORT_ALPHA_BLEND = 2
} fx_import_alpha_mode;

/* Which of the Khronos material extensions a material has. */
typedef enum fx_import_material_extension {
    FX_IMPORT_MATERIAL_UNLIT = 1u << 0,
    FX_IMPORT_MATERIAL_EMISSIVE_STRENGTH = 1u << 1,
    FX_IMPORT_MATERIAL_IOR = 1u << 2,
    FX_IMPORT_MATERIAL_SPECULAR = 1u << 3,
    FX_IMPORT_MATERIAL_CLEARCOAT = 1u << 4,
    FX_IMPORT_MATERIAL_SHEEN = 1u << 5,
    FX_IMPORT_MATERIAL_TRANSMISSION = 1u << 6,
    FX_IMPORT_MATERIAL_VOLUME = 1u << 7,
    FX_IMPORT_MATERIAL_IRIDESCENCE = 1u << 8,
    FX_IMPORT_MATERIAL_ANISOTROPY = 1u << 9,
    FX_IMPORT_MATERIAL_DISPERSION = 1u << 10,
    FX_IMPORT_MATERIAL_MTOON = 1u << 11
} fx_import_material_extension;

typedef enum fx_import_outline_mode {
    FX_IMPORT_OUTLINE_NONE = 0,
    FX_IMPORT_OUTLINE_WORLD = 1,  /* width in metres */
    FX_IMPORT_OUTLINE_SCREEN = 2  /* width as a share of the screen's height */
} fx_import_outline_mode;

/* MToon as VRM 1.0 says it, colours linear: a 0.x's turned into 1.0's as
 * UniVRM's migration does. What 1.0 keeps in the glTF material - the base
 * colour, emission, normal map, alpha and culling, the base picture's
 * transform - is here too, as the avatar's own material says it: a 0.x's
 * from its properties, a 1.0's copied from its glTF material. */
typedef struct fx_import_mtoon {
    uint32_t version;             /* 0 for a 0.x's, 1 for a 1.0's */
    uint32_t alpha_mode;
    float alpha_cutoff;
    uint32_t double_sided;
    float base_color[4];
    fx_import_texture_ref base_color_texture;
    float emissive[3];
    fx_import_texture_ref emissive_texture;
    float normal_scale;
    fx_import_texture_ref normal_texture;
    float shade_color[3];
    fx_import_texture_ref shade_multiply_texture;
    float shading_shift;
    float shading_shift_texture_scale;
    fx_import_texture_ref shading_shift_texture;
    float shading_toony;
    float gi_equalization;
    float matcap_color[3];
    fx_import_texture_ref matcap_texture;
    float rim_color[3];
    float rim_fresnel_power;
    float rim_lift;
    float rim_lighting_mix;
    fx_import_texture_ref rim_multiply_texture;
    uint32_t outline_mode;        /* fx_import_outline_mode */
    float outline_width;
    fx_import_texture_ref outline_width_texture;
    float outline_color[3];
    float outline_lighting_mix;
    fx_import_texture_ref uv_animation_mask_texture;
    float uv_scroll[2];
    float uv_rotation;
    uint32_t transparent_with_z_write;
    int32_t render_queue_offset;  /* -9 to 9 */
    float receive_shadow_rate;    /* a 0.x's own: 1 for a 1.0's */
    float light_color_attenuation;
} fx_import_mtoon;

/* glTF's metallic-roughness material and its Khronos extensions, as the
 * file says them; an FBX's as Blender's glTF writer would say them. */
typedef struct fx_import_material {
    const char *name;
    uint32_t extensions;          /* fx_import_material_extension */
    uint32_t alpha_mode;          /* fx_import_alpha_mode */
    float alpha_cutoff;
    uint32_t double_sided;
    float base_color[4];
    fx_import_texture_ref base_color_texture;
    float metallic;
    float roughness;
    fx_import_texture_ref metallic_roughness_texture;
    float normal_scale;
    fx_import_texture_ref normal_texture;
    float occlusion_strength;
    fx_import_texture_ref occlusion_texture;
    float emissive[3];
    float emissive_strength;
    fx_import_texture_ref emissive_texture;
    float ior;
    float specular;
    float specular_color[3];
    fx_import_texture_ref specular_texture;
    fx_import_texture_ref specular_color_texture;
    float clearcoat;
    float clearcoat_roughness;
    fx_import_texture_ref clearcoat_texture;
    fx_import_texture_ref clearcoat_roughness_texture;
    fx_import_texture_ref clearcoat_normal_texture;
    float sheen_color[3];
    float sheen_roughness;
    fx_import_texture_ref sheen_color_texture;
    fx_import_texture_ref sheen_roughness_texture;
    float transmission;
    fx_import_texture_ref transmission_texture;
    float thickness;
    float attenuation_distance;   /* 0 for none: forever */
    float attenuation_color[3];
    fx_import_texture_ref thickness_texture;
    float iridescence;
    float iridescence_ior;
    float iridescence_thickness_min;
    float iridescence_thickness_max; /* nanometres */
    fx_import_texture_ref iridescence_texture;
    fx_import_texture_ref iridescence_thickness_texture;
    float anisotropy;
    float anisotropy_rotation;
    fx_import_texture_ref anisotropy_texture;
    float dispersion;
    const fx_import_mtoon *mtoon; /* an avatar's own material, or NULL */
    const char *extras;
} fx_import_material;

/* ---------------------------------------------------------------- pictures */

typedef enum fx_import_image_usage {
    FX_IMPORT_USAGE_COLOR = 1u << 0,   /* sRGB colour: BC7 */
    FX_IMPORT_USAGE_DATA = 1u << 1,    /* linear numbers: BC7 */
    FX_IMPORT_USAGE_NORMAL = 1u << 2,  /* a normal map: BC5 */
    FX_IMPORT_USAGE_HDR = 1u << 3      /* light past one: BC6H */
} fx_import_image_usage;

typedef enum fx_import_texture_format {
    FX_IMPORT_FORMAT_NONE = 0,
    FX_IMPORT_FORMAT_RGBA8 = 1,
    FX_IMPORT_FORMAT_RGBA8_SRGB = 2,
    FX_IMPORT_FORMAT_BC7 = 3,
    FX_IMPORT_FORMAT_BC7_SRGB = 4,
    FX_IMPORT_FORMAT_BC5 = 5,        /* red and green: a normal map's x and y */
    FX_IMPORT_FORMAT_BC6H = 6,       /* unsigned half floats */
    FX_IMPORT_FORMAT_RGBA32F = 7,
    /* Only as a DDS picture stores them: 8 bytes a block for BC1 and BC4. */
    FX_IMPORT_FORMAT_BC1 = 8,
    FX_IMPORT_FORMAT_BC1_SRGB = 9,
    FX_IMPORT_FORMAT_BC3 = 10,
    FX_IMPORT_FORMAT_BC3_SRGB = 11,
    FX_IMPORT_FORMAT_BC4 = 12        /* red alone */
} fx_import_texture_format;

#define FX_IMPORT_MAX_MIPS 16

/* A picture as it is stored, and once processed as the GPU reads it. A DDS
 * picture, decoded or compressed, keeps its blocks - BC1, BC3, BC4, BC5,
 * BC6H or BC7 - as they are with the mips it has, sRGB where it is shown
 * as colour: its pixels are never made, and the mips larger than the size
 * asked are left out. */
typedef struct fx_import_image {
    const char *name;
    const char *uri;              /* where it is beside the file, or NULL for one inside it */
    const char *mime_type;        /* as the file says, or "" */
    uint32_t usage;               /* fx_import_image_usage, from the materials that show it */
    uint32_t encoded_size;
    const uint8_t *encoded;       /* as stored: PNG, JPEG, TGA, DDS...; NULL for one not read */
    uint32_t width;               /* once decoded */
    uint32_t height;
    const uint8_t *pixels;        /* RGBA8, or for an HDR picture RGBA32F; NULL unless kept */
    uint32_t format;              /* fx_import_texture_format of data */
    uint32_t mip_count;
    uint32_t mip_offsets[FX_IMPORT_MAX_MIPS];
    uint32_t mip_sizes[FX_IMPORT_MAX_MIPS];
    uint64_t data_size;
    const uint8_t *data;          /* every mip, the largest first */
} fx_import_image;

/* ------------------------------------------------------------ skins, bones */

/* A skeleton: the nodes that are its bones, in the order a vertex names
 * them, each one's inverse bind matrix, and each one as a bone: its parent
 * the nearest bone above it, its rest from there, nodes between folded in. */
typedef struct fx_import_skin {
    const char *name;
    uint32_t joint_count;
    const uint32_t *joints;       /* node indices */
    const float *inverse_binds;   /* 16 a joint, column-major */
    const int32_t *bone_parents;  /* a joint index, or FX_IMPORT_NONE */
    const float *bone_rests;      /* 10 a joint: translation, rotation (x, y, z, w), scale */
    int32_t skeleton;             /* the node its top bones hang from, or FX_IMPORT_NONE */
} fx_import_skin;

/* -------------------------------------------------------------- animations */

typedef enum fx_import_path {
    FX_IMPORT_PATH_TRANSLATION = 0,
    FX_IMPORT_PATH_ROTATION = 1,
    FX_IMPORT_PATH_SCALE = 2,
    FX_IMPORT_PATH_WEIGHTS = 3
} fx_import_path;

typedef enum fx_import_interpolation {
    FX_IMPORT_LINEAR = 0,
    FX_IMPORT_STEP = 1,
    FX_IMPORT_CUBIC = 2
} fx_import_interpolation;

/* One node's place, turn or size over time, or one morph's weight. On a
 * cubic spline each key is three values: the tangent in, the value, the
 * tangent out. */
typedef struct fx_import_channel {
    uint32_t node;
    uint32_t path;                /* fx_import_path */
    uint32_t interpolation;
    uint32_t morph;               /* for weights: which of the node's mesh's morphs */
    uint32_t key_count;
    uint32_t width;               /* numbers a value: 3, 4 or 1 */
    const float *times;           /* seconds, rising */
    const float *values;
} fx_import_channel;

typedef struct fx_import_animation {
    const char *name;
    float duration;               /* its last key's time */
    uint32_t channel_count;
    const fx_import_channel *channels;
} fx_import_animation;

/* ---------------------------------------------------------- cameras, lights */

typedef struct fx_import_camera {
    const char *name;
    uint32_t orthographic;
    float yfov;                   /* radians */
    float aspect;                 /* 0 for the screen's */
    float ymag;                   /* half the height, for an orthographic one */
    float znear;
    float zfar;                   /* 0 for none */
} fx_import_camera;

typedef enum fx_import_light_kind {
    FX_IMPORT_LIGHT_DIRECTIONAL = 0,
    FX_IMPORT_LIGHT_POINT = 1,
    FX_IMPORT_LIGHT_SPOT = 2
} fx_import_light_kind;

typedef struct fx_import_light {
    const char *name;
    uint32_t kind;
    float color[3];
    float intensity;              /* glTF's: lux for a sun, candela otherwise */
    float range;                  /* 0 for none */
    float inner_cone;
    float outer_cone;
} fx_import_light;

/* -------------------------------------------------------------------- VRM */

/* A person's bones by VRM 1.0's names, in its order. */
typedef enum fx_import_human_bone {
    FX_HUMAN_HIPS, FX_HUMAN_SPINE, FX_HUMAN_CHEST, FX_HUMAN_UPPER_CHEST, FX_HUMAN_NECK, FX_HUMAN_HEAD,
    FX_HUMAN_LEFT_EYE, FX_HUMAN_RIGHT_EYE, FX_HUMAN_JAW,
    FX_HUMAN_LEFT_UPPER_LEG, FX_HUMAN_LEFT_LOWER_LEG, FX_HUMAN_LEFT_FOOT, FX_HUMAN_LEFT_TOES,
    FX_HUMAN_RIGHT_UPPER_LEG, FX_HUMAN_RIGHT_LOWER_LEG, FX_HUMAN_RIGHT_FOOT, FX_HUMAN_RIGHT_TOES,
    FX_HUMAN_LEFT_SHOULDER, FX_HUMAN_LEFT_UPPER_ARM, FX_HUMAN_LEFT_LOWER_ARM, FX_HUMAN_LEFT_HAND,
    FX_HUMAN_RIGHT_SHOULDER, FX_HUMAN_RIGHT_UPPER_ARM, FX_HUMAN_RIGHT_LOWER_ARM, FX_HUMAN_RIGHT_HAND,
    FX_HUMAN_LEFT_THUMB_METACARPAL, FX_HUMAN_LEFT_THUMB_PROXIMAL, FX_HUMAN_LEFT_THUMB_DISTAL,
    FX_HUMAN_LEFT_INDEX_PROXIMAL, FX_HUMAN_LEFT_INDEX_INTERMEDIATE, FX_HUMAN_LEFT_INDEX_DISTAL,
    FX_HUMAN_LEFT_MIDDLE_PROXIMAL, FX_HUMAN_LEFT_MIDDLE_INTERMEDIATE, FX_HUMAN_LEFT_MIDDLE_DISTAL,
    FX_HUMAN_LEFT_RING_PROXIMAL, FX_HUMAN_LEFT_RING_INTERMEDIATE, FX_HUMAN_LEFT_RING_DISTAL,
    FX_HUMAN_LEFT_LITTLE_PROXIMAL, FX_HUMAN_LEFT_LITTLE_INTERMEDIATE, FX_HUMAN_LEFT_LITTLE_DISTAL,
    FX_HUMAN_RIGHT_THUMB_METACARPAL, FX_HUMAN_RIGHT_THUMB_PROXIMAL, FX_HUMAN_RIGHT_THUMB_DISTAL,
    FX_HUMAN_RIGHT_INDEX_PROXIMAL, FX_HUMAN_RIGHT_INDEX_INTERMEDIATE, FX_HUMAN_RIGHT_INDEX_DISTAL,
    FX_HUMAN_RIGHT_MIDDLE_PROXIMAL, FX_HUMAN_RIGHT_MIDDLE_INTERMEDIATE, FX_HUMAN_RIGHT_MIDDLE_DISTAL,
    FX_HUMAN_RIGHT_RING_PROXIMAL, FX_HUMAN_RIGHT_RING_INTERMEDIATE, FX_HUMAN_RIGHT_RING_DISTAL,
    FX_HUMAN_RIGHT_LITTLE_PROXIMAL, FX_HUMAN_RIGHT_LITTLE_INTERMEDIATE, FX_HUMAN_RIGHT_LITTLE_DISTAL,
    FX_HUMAN_BONE_COUNT
} fx_import_human_bone;

/* VRM's expression presets, in its order. */
typedef enum fx_import_preset {
    FX_PRESET_HAPPY, FX_PRESET_ANGRY, FX_PRESET_SAD, FX_PRESET_RELAXED, FX_PRESET_SURPRISED,
    FX_PRESET_AA, FX_PRESET_IH, FX_PRESET_OU, FX_PRESET_EE, FX_PRESET_OH,
    FX_PRESET_BLINK, FX_PRESET_BLINK_LEFT, FX_PRESET_BLINK_RIGHT,
    FX_PRESET_LOOK_UP, FX_PRESET_LOOK_DOWN, FX_PRESET_LOOK_LEFT, FX_PRESET_LOOK_RIGHT,
    FX_PRESET_NEUTRAL,
    FX_PRESET_COUNT
} fx_import_preset;

/* What a file says of one permission: one of the spec's values (or its
 * default where it says nothing), something the spec has not - which allows
 * nothing - or nothing at all, where VRM 0.x has no such permission. */
typedef enum fx_import_said {
    FX_SAID_IS = 0,
    FX_SAID_UNKNOWN = 1,
    FX_SAID_UNSAID = 2
} fx_import_said;

typedef struct fx_import_permission {
    uint32_t said;                /* fx_import_said */
    uint32_t value;               /* the value below, or 0 and 1 for false and true */
    const char *text;             /* as the file spells an unknown one, else "" */
} fx_import_permission;

typedef enum fx_import_avatar_permission { FX_AVATAR_ONLY_AUTHOR, FX_AVATAR_ONLY_SEPARATELY_LICENSED_PERSON, FX_AVATAR_EVERYONE } fx_import_avatar_permission;
typedef enum fx_import_commercial_usage { FX_COMMERCIAL_PERSONAL_NON_PROFIT, FX_COMMERCIAL_PERSONAL_PROFIT, FX_COMMERCIAL_CORPORATION } fx_import_commercial_usage;
typedef enum fx_import_credit_notation { FX_CREDIT_REQUIRED, FX_CREDIT_UNNECESSARY } fx_import_credit_notation;
typedef enum fx_import_modification { FX_MODIFICATION_PROHIBITED, FX_MODIFICATION_ALLOW, FX_MODIFICATION_ALLOW_REDISTRIBUTION } fx_import_modification;

typedef struct fx_import_vrm_meta {
    const char *name;
    const char *version;
    uint32_t author_count;
    const char *const *authors;
    const char *copyright;
    const char *contact;
    uint32_t reference_count;
    const char *const *references;
    const char *third_party_licenses;
    int32_t thumbnail;            /* an image, or FX_IMPORT_NONE */
    const char *license_url;
    const char *license_name;     /* a 0.x's licence by name, or "" */
    const char *other_license_url;
    const char *other_permission_url;
    fx_import_permission avatar_permission;
    fx_import_permission allow_excessively_violent_usage;
    fx_import_permission allow_excessively_sexual_usage;
    fx_import_permission commercial_usage;
    fx_import_permission allow_political_or_religious_usage;
    fx_import_permission allow_antisocial_or_hate_usage;
    fx_import_permission credit_notation;
    fx_import_permission allow_redistribution;
    fx_import_permission modification;
} fx_import_vrm_meta;

typedef enum fx_import_override { FX_OVERRIDE_NONE, FX_OVERRIDE_BLOCK, FX_OVERRIDE_BLEND } fx_import_override;
typedef enum fx_import_color_kind { FX_COLOR_BASE, FX_COLOR_EMISSION, FX_COLOR_SHADE, FX_COLOR_MATCAP, FX_COLOR_RIM, FX_COLOR_OUTLINE } fx_import_color_kind;

typedef struct fx_import_morph_bind { uint32_t node; uint32_t index; float weight; } fx_import_morph_bind;
typedef struct fx_import_color_bind { uint32_t material; uint32_t kind; float value[4]; } fx_import_color_bind;
typedef struct fx_import_texture_bind { uint32_t material; float scale[2]; float offset[2]; } fx_import_texture_bind;

typedef struct fx_import_expression {
    const char *name;             /* a preset's as 1.0 spells it, blinkLeft, or its own */
    int32_t preset;               /* fx_import_preset, or FX_IMPORT_NONE */
    uint32_t binary;
    uint32_t override_blink;
    uint32_t override_look_at;
    uint32_t override_mouth;
    uint32_t morph_count;
    uint32_t color_count;
    uint32_t texture_count;
    const fx_import_morph_bind *morphs;
    const fx_import_color_bind *colors;
    const fx_import_texture_bind *textures;
} fx_import_expression;

typedef struct fx_import_range_map { float input_max; float output_scale; } fx_import_range_map;

typedef struct fx_import_look_at {
    uint32_t expression;          /* 0: it turns its eye bones; 1: it makes its look expressions */
    float offset[3];              /* from the head bone, in the model's space at rest */
    fx_import_range_map horizontal_inner;
    fx_import_range_map horizontal_outer;
    fx_import_range_map vertical_down;
    fx_import_range_map vertical_up;
} fx_import_look_at;

typedef enum fx_import_first_person { FX_FIRST_PERSON_AUTO, FX_FIRST_PERSON_BOTH, FX_FIRST_PERSON_THIRD_ONLY, FX_FIRST_PERSON_FIRST_ONLY } fx_import_first_person;

typedef struct fx_import_mesh_annotation { uint32_t node; uint32_t kind; } fx_import_mesh_annotation;

typedef struct fx_import_spring_joint {
    uint32_t node;
    int32_t tail;                 /* the next joint's node, or FX_IMPORT_NONE for a point 7 cm past it,
                                     along the way from its parent: a 0.x chain's end, as UniVRM has it */
    float hit_radius;
    float stiffness;
    float gravity_power;
    float gravity_dir[3];
    float drag_force;
} fx_import_spring_joint;

typedef struct fx_import_spring {
    const char *name;
    uint32_t joint_count;
    uint32_t group_count;
    int32_t center;               /* a node, or FX_IMPORT_NONE for the world */
    const fx_import_spring_joint *joints;
    const uint32_t *collider_groups;
} fx_import_spring;

typedef struct fx_import_collider {
    uint32_t node;
    uint32_t capsule;             /* 0: a sphere at offset; 1: drawn out from offset to tail */
    float offset[3];
    float radius;
    float tail[3];
} fx_import_collider;

typedef struct fx_import_collider_group {
    const char *name;
    uint32_t collider_count;
    const uint32_t *colliders;
} fx_import_collider_group;

typedef enum fx_import_constraint_kind { FX_CONSTRAINT_ROLL, FX_CONSTRAINT_AIM, FX_CONSTRAINT_ROTATION } fx_import_constraint_kind;
typedef enum fx_import_axis { FX_AXIS_POSITIVE_X, FX_AXIS_NEGATIVE_X, FX_AXIS_POSITIVE_Y, FX_AXIS_NEGATIVE_Y, FX_AXIS_POSITIVE_Z, FX_AXIS_NEGATIVE_Z } fx_import_axis;

/* VRMC_node_constraint, in the order they are to be worked out: each after
 * those its source depends on. */
typedef struct fx_import_constraint {
    uint32_t node;
    uint32_t kind;                /* fx_import_constraint_kind */
    uint32_t source;
    uint32_t axis;                /* fx_import_axis: a roll's X, Y or Z, an aim's any */
    float weight;
} fx_import_constraint;

/* The head's ellipsoid, fitted to the face's skin at rest: in the head
 * bone's space, axis along its own x, y and z after rotation. */
typedef struct fx_import_head {
    uint32_t found;
    float center[3];
    float rotation[4];
    float radii[3];
} fx_import_head;

typedef struct fx_import_avatar {
    uint32_t version;             /* 0 for 0.x, 1 for 1.0 */
    const char *spec_version;
    const char *exporter;
    float front[3];               /* +Z for 1.0, -Z for 0.x */
    fx_import_vrm_meta meta;
    int32_t human_bones[FX_HUMAN_BONE_COUNT]; /* each a node, or FX_IMPORT_NONE */
    uint32_t expression_count;
    const fx_import_expression *expressions; /* the presets first, in their order, then its own */
    fx_import_look_at look_at;
    uint32_t annotation_count;
    const fx_import_mesh_annotation *first_person;
    uint32_t spring_count;
    const fx_import_spring *springs;
    uint32_t collider_count;
    const fx_import_collider *colliders;
    uint32_t collider_group_count;
    const fx_import_collider_group *collider_groups;
    uint32_t constraint_count;
    const fx_import_constraint *constraints;
    fx_import_head head;          /* once toon data is made */
} fx_import_avatar;

/* What a .vrma's nodes stand for. */
typedef struct fx_import_expression_node { const char *name; uint32_t node; } fx_import_expression_node;

typedef struct fx_import_motion {
    const char *spec_version;
    int32_t human_bones[FX_HUMAN_BONE_COUNT];
    uint32_t expression_count;
    const fx_import_expression_node *expressions;
    int32_t look_at;              /* the node whose turn says where the eyes look, or FX_IMPORT_NONE */
    float offset_from_head[3];
} fx_import_motion;

/* ------------------------------------------------------------------ scene */

typedef struct fx_import_scene {
    uint32_t abi_version;
    uint32_t source;              /* fx_import_source */
    /* What one of the file's units was, in metres, and whether its axes
     * were turned into glTF's: an FBX's, as its global settings said them. */
    float unit_in_metres;
    uint32_t axes_converted;
    uint32_t node_count;
    uint32_t root_count;
    uint32_t mesh_count;
    uint32_t material_count;
    uint32_t image_count;
    uint32_t skin_count;
    uint32_t animation_count;
    uint32_t camera_count;
    uint32_t light_count;
    uint32_t note_count;
    const fx_import_node *nodes;
    const uint32_t *roots;
    const fx_import_mesh *meshes;
    const fx_import_material *materials;
    const fx_import_image *images;
    const fx_import_skin *skins;
    const fx_import_animation *animations;
    const fx_import_camera *cameras;
    const fx_import_light *lights;
    const fx_import_avatar *avatar;  /* a VRM's, or NULL */
    const fx_import_motion *motion;  /* a .vrma's, or NULL */
    const char *const *notes;        /* what was left out or does not hold, a line each */
    const char *extras;              /* the file's extras and extensions as JSON text, or NULL */
} fx_import_scene;

FX_IMPORT_API uint32_t fx_import_abi_version(void);

/* What the first bytes say the file is: an fx_import_source, or -1. */
FX_IMPORT_API int32_t fx_import_detect(const uint8_t *bytes, size_t size);

/* Reads a model. The bytes are read during the call only, and what the
 * scene holds is its own, but with FX_IMPORT_BORROW_BYTES. options may be
 * NULL for the defaults. */
FX_IMPORT_API fx_import_status fx_import_read(const uint8_t *bytes, size_t size, const fx_import_options *options,
                                              fx_import_scene **scene);

/* A mesh made in code: positions, normals and first coordinates a vertex
 * (coordinates NULL for none), its triangles, and its surfaces - NULL for
 * one of every triangle. */
typedef struct fx_import_mesh_input {
    uint32_t vertex_count;
    uint32_t index_count;
    uint32_t surface_count;
    uint32_t reserved;
    const float *positions;             /* 3 a vertex */
    const float *normals;               /* 3 */
    const float *uv0;                   /* 2, or NULL */
    const uint32_t *indices;            /* three a triangle */
    const fx_import_surface *surfaces;  /* or NULL */
} fx_import_mesh_input;

/* A scene whose one mesh is `input`, copied, with its tangents and what
 * flags asks made as fx_import_read makes it: FX_IMPORT_MESHLETS,
 * FX_IMPORT_CLUSTER_LOD. It has no node, material or picture. */
FX_IMPORT_API fx_import_status fx_import_mesh_scene(const fx_import_mesh_input *input, uint32_t flags, fx_import_scene **scene);

/* Makes for mesh `index` what flags asks: FX_IMPORT_MESHLETS,
 * FX_IMPORT_CLUSTER_LOD and FX_IMPORT_TOON. Safe on any thread at once for
 * different meshes, though toon data reads the scene's avatar; a mesh done
 * already is not done again. */
FX_IMPORT_API fx_import_status fx_import_process_mesh(fx_import_scene *scene, uint32_t index, uint32_t flags);

/* Decodes and compresses picture `index`: FX_IMPORT_DECODE_IMAGES,
 * FX_IMPORT_COMPRESS_IMAGES, FX_IMPORT_KEEP_IMAGE_PIXELS. Safe on any thread
 * at once for different pictures. A DDS picture's data points into its
 * encoded bytes. */
FX_IMPORT_API fx_import_status fx_import_process_image(fx_import_scene *scene, uint32_t index, uint32_t flags,
                                                       uint32_t max_size);

/* Gives back picture `index`'s bytes once the caller has taken what it
 * needs of them: its encoded bytes where the scene holds its own copy, and
 * its pixels and data. They are NULL after, with no mips, and the picture is
 * processed no more; its name, uri, usage, size and format stay. Safe on any
 * thread at once for different pictures, but not while that picture is
 * processed, nor while the toon data or the clips are made. */
FX_IMPORT_API void fx_import_release_image(fx_import_scene *scene, uint32_t index);

/* Finds the head and fits its ellipsoid: after every mesh's toon data, for
 * an avatar. Done by fx_import_read with FX_IMPORT_TOON. */
FX_IMPORT_API void fx_import_finish_toon(fx_import_scene *scene);

/* ------------------------------------------------------------------ clips */

typedef enum fx_import_clip_flag {
    /* The model's animations as a person's: each of its person's bones a
     * humanoid track in a person's own space, which plays on any avatar.
     * A .vrma's are always read so. */
    FX_IMPORT_CLIPS_HUMANOID = 1u << 0,
    /* Every clip loops; else those whose names end in "loop". */
    FX_IMPORT_CLIPS_LOOP = 1u << 1,
    /* Each track thinned of the keys a straight way between others gives,
     * to within 0.0004, and a track that never moves one key: a key a
     * frame, as a file samples it, made small and fit to edit. */
    FX_IMPORT_CLIPS_THIN = 1u << 2
} fx_import_clip_flag;

/* The scene's animations as an animation library: the text of the .anim
 * file the engine plays, the same kind of asset as one keyed by hand. Each
 * animation - an FBX's animation stack - is a clip by its name, with bone,
 * morph, node, humanoid and expression tracks. human_bones names the
 * person's bones (FX_HUMAN_BONE_COUNT nodes, FX_IMPORT_NONE for one it has
 * not) for FX_IMPORT_CLIPS_HUMANOID; NULL for the avatar's. The text is the
 * scene's, kept until fx_import_free; not to be made while a mesh, a
 * picture or the toon data is. */
FX_IMPORT_API fx_import_status fx_import_clips(fx_import_scene *scene, uint32_t flags, const int32_t *human_bones, const char **json,
                                               size_t *length);

FX_IMPORT_API void fx_import_free(fx_import_scene *scene);

/* ---------------------------------------------------- pictures on their own */

/* The blocks of one picture level: RGBA8 rows (or RGBA32F rows for BC6H),
 * tightly packed, compressed into out, 16 bytes a 4x4 block, rows of
 * blocks top first: BC7, BC5 and BC6H. out must hold
 * fx_import_compressed_size bytes. */
FX_IMPORT_API uint64_t fx_import_compressed_size(uint32_t format, uint32_t width, uint32_t height);
FX_IMPORT_API fx_import_status fx_import_compress(uint32_t format, const void *pixels, uint32_t width, uint32_t height,
                                                  uint8_t *out);
/* The other way, for checking, from any block format: RGBA8 out, or RGBA32F for BC6H. */
FX_IMPORT_API fx_import_status fx_import_decompress(uint32_t format, const uint8_t *blocks, uint32_t width, uint32_t height,
                                                    void *pixels);

/* --------------------------------------------------------- names, for tools */

/* VRM 1.0's name for a human bone, leftUpperArm, and for a preset,
 * blinkLeft; "" past the last. */
FX_IMPORT_API const char *fx_import_human_bone_name(uint32_t bone);
FX_IMPORT_API const char *fx_import_preset_name(uint32_t preset);

#ifdef __cplusplus
}
#endif

#endif
