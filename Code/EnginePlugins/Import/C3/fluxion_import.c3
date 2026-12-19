// SPDX-License-Identifier: MIT OR Apache-2.0
<*
 Fluxion Import for C3: glTF, VRM, VRM animations and FBX read into one
 scene of plain data, and what is made from it at import - meshlets and their
 levels, toon data, BC pictures, .anim clip libraries. Through its C core
 (Code/EnginePlugins/Import/fluxion_import.h): link the static library
 (`zig build native` -> zig-out/lib/fluxion_import_static.lib or
 libfluxion_import_static.a) or the shared one.

 ```c3
 import fluxion::importer;

 importer::Options options = importer::default_options();
 importer::Scene* scene = importer::read(bytes, &options)!;
 defer importer::free(scene);
 foreach (&mesh : scene.mesh_slice()) { ... }
 String clips = importer::clips(scene)!;     // the .anim library's text, the scene's
 ```

 Every fallible function returns an Optional whose excuse names what the C
 core said: `importer::BAD_MODEL`, `importer::UNSUPPORTED_MODEL` and the rest.
*>
module fluxion::importer;

// ------------------------------------------------------------------- C ABI

const uint ABI_VERSION = 1;
const int NONE = -1;

enum Source : uint
{
	GLTF,
	<* .glb, .vrm, .vrma *>
	GLB,
	FBX_BINARY,
	FBX_ASCII,
	<* A mesh made in code, by mesh_scene. *>
	MESH,
}

// What fx_import_options.flags and fx_import_process_mesh/_image ask for.
const uint MESHLETS = 1u << 0;
const uint CLUSTER_LOD = 1u << 1;
const uint TOON = 1u << 2;
const uint DECODE_IMAGES = 1u << 3;
const uint COMPRESS_IMAGES = 1u << 4;
const uint FETCH_IMAGES = 1u << 5;
const uint KEEP_IMAGE_PIXELS = 1u << 6;
<* The bytes given to `read` outlive the scene: pictures in them are pointed at. *>
const uint BORROW_BYTES = 1u << 7;

// fx_import_clip_flag
const uint CLIPS_HUMANOID = 1u << 0;
const uint CLIPS_LOOP = 1u << 1;
const uint CLIPS_THIN = 1u << 2;

const uint MESHLET_VERTICES = 64;
const uint MESHLET_TRIANGLES = 124;
const uint NO_GROUP = 0xFFFF_FFFF;  // a level-0 meshlet's source
const uint MAX_MIPS = 16;
const uint HUMAN_BONE_COUNT = 55;
const uint PRESET_COUNT = 18;

enum ToonPart : uint
{
	NONE,
	FACE,
	FACE_DETAIL,
	HAIR,
	BODY,
}

enum AlphaMode : uint
{
	OPAQUE,
	MASK,
	BLEND,
}

enum TextureFormat : uint
{
	NONE,
	RGBA8,
	RGBA8_SRGB,
	BC7,
	BC7_SRGB,
	<* A normal map's x and y. *>
	BC5,
	<* Unsigned half floats. *>
	BC6H,
	RGBA32F,
	<* Only as a DDS picture stores them. *>
	BC1,
	BC1_SRGB,
	BC3,
	BC3_SRGB,
	<* Red alone. *>
	BC4,
}

// fx_import_image_usage
const uint USAGE_COLOR = 1u << 0;
const uint USAGE_DATA = 1u << 1;
const uint USAGE_NORMAL = 1u << 2;
const uint USAGE_HDR = 1u << 3;

enum Path : uint
{
	TRANSLATION,
	ROTATION,
	SCALE,
	WEIGHTS,
}

enum Interpolation : uint
{
	LINEAR,
	STEP,
	CUBIC,
}

<* Reads a file the model names, as the model writes its uri; null for none. *>
alias FetchFn = fn char*(void* context, ZString uri, usz* size);
alias ReleaseFn = fn void(void* context, char* bytes, usz size);

<* fx_import_options. Start from `importer::default_options()`. *>
struct Options
{
	uint flags;
	<* Multiplies every length, after the file's unit is made metres. *>
	float scale;
	<* The longest side a compressed picture is kept at; 0 keeps its own. *>
	uint max_image_size;
	FetchFn fetch;
	ReleaseFn release;
	void* fetch_context;
}

struct TextureRef
{
	<* Into Scene.images, or NONE. *>
	int image;
	uint uv_set;
	float[2] offset;
	float[2] scale;
	float rotation;
	uint sampler;
}

struct Node
{
	ZString name;
	int parent;
	uint child_count;
	uint* children;
	float[3] translation;
	<* x, y, z, w *>
	float[4] rotation;
	float[3] scale;
	int mesh;
	int skin;
	int camera;
	int light;
	uint weight_count;
	float* weights;
	ZString extras;
}

struct Surface
{
	uint first_index;
	uint index_count;
	int material;
	ToonPart toon_part;
}

<* A mesh made in code: uv0 null for none, surfaces null for one of every triangle. *>
struct MeshInput
{
	uint vertex_count;
	uint index_count;
	uint surface_count;
	uint reserved;
	float* positions;
	float* normals;
	float* uv0;
	uint* indices;
	Surface* surfaces;
}

struct MorphDelta
{
	uint vertex;
	float[3] position;
	float[3] normal;
}

struct Morph
{
	ZString name;
	float weight;
	uint delta_count;
	MorphDelta* deltas;
}

struct Meshlet
{
	uint vertex_offset;
	uint triangle_offset;
	uint vertex_count;
	uint triangle_count;
	uint surface;
	uint level;
	uint group;
	uint source;  // the group it was simplified from, or NO_GROUP
	float[3] center;
	float radius;
	float[3] cone_axis;
	float cone_cutoff;
	float[3] cone_apex;
	float lod_error;
	float[3] lod_center;
	float lod_radius;
	float[3] parent_center;
	float parent_radius;
	float parent_error;
	float[3] padding;
}

struct MeshletGroup
{
	uint first_meshlet;
	uint meshlet_count;
	uint level;
	float error;
	float[3] center;
	float radius;
}

struct Mesh
{
	ZString name;
	uint vertex_count;
	uint index_count;
	uint surface_count;
	uint morph_count;
	float* positions;
	float* normals;
	float* tangents;
	float* uv0;
	float* uv1;
	float* colors;
	ushort* joints;
	float* weights;
	uint* indices;
	Surface* surfaces;
	Morph* morphs;
	float[3] bounds_min;
	float[3] bounds_max;
	uint meshlet_count;
	uint meshlet_vertex_count;
	uint meshlet_triangle_count;
	uint meshlet_group_count;
	uint lod_level_count;
	uint reserved;
	Meshlet* meshlets;
	uint* meshlet_vertices;
	char* meshlet_triangles;
	MeshletGroup* meshlet_groups;
	float* outline_normals;
	float* face_normals;
	ZString extras;
}

struct Mtoon
{
	uint version;
	AlphaMode alpha_mode;
	float alpha_cutoff;
	uint double_sided;
	float[4] base_color;
	TextureRef base_color_texture;
	float[3] emissive;
	TextureRef emissive_texture;
	float normal_scale;
	TextureRef normal_texture;
	float[3] shade_color;
	TextureRef shade_multiply_texture;
	float shading_shift;
	float shading_shift_texture_scale;
	TextureRef shading_shift_texture;
	float shading_toony;
	float gi_equalization;
	float[3] matcap_color;
	TextureRef matcap_texture;
	float[3] rim_color;
	float rim_fresnel_power;
	float rim_lift;
	float rim_lighting_mix;
	TextureRef rim_multiply_texture;
	uint outline_mode;
	float outline_width;
	TextureRef outline_width_texture;
	float[3] outline_color;
	float outline_lighting_mix;
	TextureRef uv_animation_mask_texture;
	float[2] uv_scroll;
	float uv_rotation;
	uint transparent_with_z_write;
	int render_queue_offset;
	float receive_shadow_rate;
	float light_color_attenuation;
}

struct Material
{
	ZString name;
	uint extensions;
	AlphaMode alpha_mode;
	float alpha_cutoff;
	uint double_sided;
	float[4] base_color;
	TextureRef base_color_texture;
	float metallic;
	float roughness;
	TextureRef metallic_roughness_texture;
	float normal_scale;
	TextureRef normal_texture;
	float occlusion_strength;
	TextureRef occlusion_texture;
	float[3] emissive;
	float emissive_strength;
	TextureRef emissive_texture;
	float ior;
	float specular;
	float[3] specular_color;
	TextureRef specular_texture;
	TextureRef specular_color_texture;
	float clearcoat;
	float clearcoat_roughness;
	TextureRef clearcoat_texture;
	TextureRef clearcoat_roughness_texture;
	TextureRef clearcoat_normal_texture;
	float[3] sheen_color;
	float sheen_roughness;
	TextureRef sheen_color_texture;
	TextureRef sheen_roughness_texture;
	float transmission;
	TextureRef transmission_texture;
	float thickness;
	float attenuation_distance;
	float[3] attenuation_color;
	TextureRef thickness_texture;
	float iridescence;
	float iridescence_ior;
	float iridescence_thickness_min;
	float iridescence_thickness_max;
	TextureRef iridescence_texture;
	TextureRef iridescence_thickness_texture;
	float anisotropy;
	float anisotropy_rotation;
	TextureRef anisotropy_texture;
	float dispersion;
	<* An avatar's own material, or null. *>
	Mtoon* mtoon;
	ZString extras;
}

struct Image
{
	ZString name;
	ZString uri;
	ZString mime_type;
	uint usage;
	uint encoded_size;
	char* encoded;
	uint width;
	uint height;
	char* pixels;
	TextureFormat format;
	uint mip_count;
	uint[MAX_MIPS] mip_offsets;
	uint[MAX_MIPS] mip_sizes;
	ulong data_size;
	char* data;
}

struct Skin
{
	ZString name;
	uint joint_count;
	uint* joints;
	float* inverse_binds;
	int* bone_parents;
	float* bone_rests;
	int skeleton;
}

struct Channel
{
	uint node;
	Path path;
	Interpolation interpolation;
	uint morph;
	uint key_count;
	uint width;
	float* times;
	float* values;
}

struct Animation
{
	ZString name;
	float duration;
	uint channel_count;
	Channel* channels;
}

struct Camera
{
	ZString name;
	uint orthographic;
	float yfov;
	float aspect;
	float ymag;
	float znear;
	float zfar;
}

struct Light
{
	ZString name;
	uint kind;
	float[3] color;
	float intensity;
	float range;
	float inner_cone;
	float outer_cone;
}

struct Permission
{
	uint said;
	uint value;
	ZString text;
}

struct VrmMeta
{
	ZString name;
	ZString version;
	uint author_count;
	ZString* authors;
	ZString copyright;
	ZString contact;
	uint reference_count;
	ZString* references;
	ZString third_party_licenses;
	int thumbnail;
	ZString license_url;
	ZString license_name;
	ZString other_license_url;
	ZString other_permission_url;
	Permission avatar_permission;
	Permission allow_excessively_violent_usage;
	Permission allow_excessively_sexual_usage;
	Permission commercial_usage;
	Permission allow_political_or_religious_usage;
	Permission allow_antisocial_or_hate_usage;
	Permission credit_notation;
	Permission allow_redistribution;
	Permission modification;
}

struct MorphBind
{
	uint node;
	uint index;
	float weight;
}

struct ColorBind
{
	uint material;
	uint kind;
	float[4] value;
}

struct TextureBind
{
	uint material;
	float[2] scale;
	float[2] offset;
}

struct Expression
{
	ZString name;
	int preset;
	uint binary;
	uint override_blink;
	uint override_look_at;
	uint override_mouth;
	uint morph_count;
	uint color_count;
	uint texture_count;
	MorphBind* morphs;
	ColorBind* colors;
	TextureBind* textures;
}

struct RangeMap
{
	float input_max;
	float output_scale;
}

struct LookAt
{
	uint expression;
	float[3] offset;
	RangeMap horizontal_inner;
	RangeMap horizontal_outer;
	RangeMap vertical_down;
	RangeMap vertical_up;
}

struct MeshAnnotation
{
	uint node;
	uint kind;
}

struct SpringJoint
{
	uint node;
	int tail;
	float hit_radius;
	float stiffness;
	float gravity_power;
	float[3] gravity_dir;
	float drag_force;
}

struct Spring
{
	ZString name;
	uint joint_count;
	uint group_count;
	int center;
	SpringJoint* joints;
	uint* collider_groups;
}

struct Collider
{
	uint node;
	uint capsule;
	float[3] offset;
	float radius;
	float[3] tail;
}

struct ColliderGroup
{
	ZString name;
	uint collider_count;
	uint* colliders;
}

struct Constraint
{
	uint node;
	uint kind;
	uint source;
	uint axis;
	float weight;
}

<* The head's ellipsoid, in the head bone's space. *>
struct Head
{
	uint found;
	float[3] center;
	float[4] rotation;
	float[3] radii;
}

struct Avatar
{
	uint version;
	ZString spec_version;
	ZString exporter;
	float[3] front;
	VrmMeta meta;
	int[HUMAN_BONE_COUNT] human_bones;
	uint expression_count;
	Expression* expressions;
	LookAt look_at;
	uint annotation_count;
	MeshAnnotation* first_person;
	uint spring_count;
	Spring* springs;
	uint collider_count;
	Collider* colliders;
	uint collider_group_count;
	ColliderGroup* collider_groups;
	uint constraint_count;
	Constraint* constraints;
	Head head;
}

struct ExpressionNode
{
	ZString name;
	uint node;
}

struct Motion
{
	ZString spec_version;
	int[HUMAN_BONE_COUNT] human_bones;
	uint expression_count;
	ExpressionNode* expressions;
	int look_at;
	float[3] offset_from_head;
}

struct Scene
{
	uint abi_version;
	Source source;
	float unit_in_metres;
	uint axes_converted;
	uint node_count;
	uint root_count;
	uint mesh_count;
	uint material_count;
	uint image_count;
	uint skin_count;
	uint animation_count;
	uint camera_count;
	uint light_count;
	uint note_count;
	Node* nodes;
	uint* roots;
	Mesh* meshes;
	Material* materials;
	Image* images;
	Skin* skins;
	Animation* animations;
	Camera* cameras;
	Light* lights;
	Avatar* avatar;
	Motion* motion;
	ZString* notes;
	ZString extras;
}

extern fn Options fx_import_default_options();
extern fn uint fx_import_abi_version();
extern fn int fx_import_detect(char* bytes, usz size);
extern fn CInt fx_import_read(char* bytes, usz size, Options* options, Scene** scene);
extern fn CInt fx_import_mesh_scene(MeshInput* input, uint flags, Scene** scene);
extern fn CInt fx_import_process_mesh(Scene* scene, uint index, uint flags);
extern fn CInt fx_import_process_image(Scene* scene, uint index, uint flags, uint max_size);
extern fn void fx_import_release_image(Scene* scene, uint index);
extern fn void fx_import_finish_toon(Scene* scene);
extern fn CInt fx_import_clips(Scene* scene, uint flags, int* human_bones, ZString* json, usz* length);
extern fn void fx_import_free(Scene* scene);
extern fn ulong fx_import_compressed_size(TextureFormat format, uint width, uint height);
extern fn CInt fx_import_compress(TextureFormat format, void* pixels, uint width, uint height, char* out);
extern fn CInt fx_import_decompress(TextureFormat format, char* blocks, uint width, uint height, void* pixels);
extern fn ZString fx_import_human_bone_name(uint bone);
extern fn ZString fx_import_preset_name(uint preset);

// ------------------------------------------------------------------ status

excuse
{
	BAD_MODEL,
	UNSUPPORTED_MODEL,
	OUT_OF_MEMORY,
	INVALID_ARGUMENT,
	UNKNOWN_FORMAT,
}

<* The excuses in fx_import_status order, from 1. *>
const fault[5] STATUS_FAULTS @local = { BAD_MODEL, UNSUPPORTED_MODEL, OUT_OF_MEMORY, INVALID_ARGUMENT, UNKNOWN_FORMAT };

<* The excuse for a non-zero fx_import_status. *>
fn fault status_fault(CInt status) => status >= 1 && status <= STATUS_FAULTS.len ? STATUS_FAULTS[status - 1] : INVALID_ARGUMENT;

macro void? check(CInt status) @local
{
	if (status != 0) return status_fault(status)~;
}

fn uint abi_version() => fx_import_abi_version();

// ----------------------------------------------------------------- reading

<* Every flag but FETCH_IMAGES and KEEP_IMAGE_PIXELS, scale 1, no size limit. *>
fn Options default_options() => fx_import_default_options();

<* What the first bytes say the file is, or none. *>
fn Source? detect(char[] bytes)
{
	int found = fx_import_detect(bytes.ptr, bytes.len);
	if (found < 0) return UNKNOWN_FORMAT~;
	return (Source)found;
}

<* A model read; `options` null for the defaults. Free it with `importer::free`. *>
fn Scene*? read(char[] bytes, Options* options = null)
{
	Scene* scene;
	check(fx_import_read(bytes.ptr, bytes.len, options, &scene))!;
	return scene;
}

<* A scene of one mesh made in code, with MESHLETS and CLUSTER_LOD made as `flags` asks. Free it with `importer::free`. *>
fn Scene*? mesh_scene(MeshInput* input, uint flags)
{
	Scene* scene;
	check(fx_import_mesh_scene(input, flags, &scene))!;
	return scene;
}

<* Meshlets, their levels and toon data for one mesh: MESHLETS, CLUSTER_LOD, TOON. *>
fn void? process_mesh(Scene* scene, uint index, uint flags) => check(fx_import_process_mesh(scene, index, flags));

<* One picture decoded and compressed: DECODE_IMAGES, COMPRESS_IMAGES, KEEP_IMAGE_PIXELS. *>
fn void? process_image(Scene* scene, uint index, uint flags, uint max_size = 0) => check(fx_import_process_image(scene, index, flags, max_size));

<* Gives back one picture's bytes, pixels and data once they are taken; its name, size and format stay. *>
fn void release_image(Scene* scene, uint index) => fx_import_release_image(scene, index);

<* Finds an avatar's head once every mesh has its toon data. *>
fn void finish_toon(Scene* scene) => fx_import_finish_toon(scene);

<*
 The scene's animations as an .anim library's text: the scene's, kept until
 `free`. `human_bones` names a person's bones for CLIPS_HUMANOID, null for
 the avatar's.
*>
fn String? clips(Scene* scene, uint flags = 0, int* human_bones = null)
{
	ZString json;
	usz length;
	check(fx_import_clips(scene, flags, human_bones, &json, &length))!;
	return (String)json[:length];
}

fn void free(Scene* scene) => fx_import_free(scene);

fn Node[] Scene.node_slice(&self) => self.nodes[:self.node_count];
fn Mesh[] Scene.mesh_slice(&self) => self.meshes[:self.mesh_count];
fn Material[] Scene.material_slice(&self) => self.materials[:self.material_count];
fn Image[] Scene.image_slice(&self) => self.images[:self.image_count];
fn Skin[] Scene.skin_slice(&self) => self.skins[:self.skin_count];
fn Animation[] Scene.animation_slice(&self) => self.animations[:self.animation_count];
fn Meshlet[] Mesh.meshlet_slice(&self) => self.meshlets[:self.meshlet_count];
fn Morph[] Mesh.morph_slice(&self) => self.morphs[:self.morph_count];
fn Surface[] Mesh.surface_slice(&self) => self.surfaces[:self.surface_count];

// ------------------------------------------------------- pictures alone

<* The bytes one level of a picture takes in `format`. *>
fn ulong compressed_size(TextureFormat format, uint width, uint height) => fx_import_compressed_size(format, width, height);

<* RGBA8 rows (RGBA32F for BC6H) into blocks; `out` holds `compressed_size` bytes. *>
fn void? compress(TextureFormat format, void* pixels, uint width, uint height, char[] out)
{
	if (out.len < compressed_size(format, width, height)) return INVALID_ARGUMENT~;
	return check(fx_import_compress(format, pixels, width, height, out.ptr));
}

<* The other way, for checking. *>
fn void? decompress(TextureFormat format, char[] blocks, uint width, uint height, void* pixels)
{
	if (blocks.len < compressed_size(format, width, height)) return INVALID_ARGUMENT~;
	return check(fx_import_decompress(format, blocks.ptr, width, height, pixels));
}

<* VRM 1.0's names: leftUpperArm, blinkLeft; "" past the last. *>
fn ZString human_bone_name(uint bone) => fx_import_human_bone_name(bone);
fn ZString preset_name(uint preset) => fx_import_preset_name(preset);
