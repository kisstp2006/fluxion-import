// SPDX-License-Identifier: MIT OR Apache-2.0
// The C3 module against Blender's FBX test set, through the structs it
// mirrors. Run with `zig build test-c3 -Dc3c=<path to c3c>`.
module fluxion::importer::tests;
import fluxion::importer;
import std::core::test;

fn void structs_are_laid_out_as_the_header_says() @test
{
	assert(Meshlet::size == 128);
	assert(MeshletGroup::size == 32);
	assert(MorphDelta::size == 28);
	assert(importer::abi_version() == importer::ABI_VERSION);
	assert(importer::human_bone_name(18) == "leftUpperArm");
	assert(importer::preset_name(11) == "blinkLeft");
}

fn void the_three_encodings_are_one_scene() @test
{
	char[] gltf = $embed("../../../Data/UnitTests/Import/Fbx/static.glb");
	char[] binary = $embed("../../../Data/UnitTests/Import/Fbx/static.fbx");
	char[] ascii = $embed("../../../Data/UnitTests/Import/Fbx/static_ascii.fbx");
	assert(importer::detect(gltf)!! == GLB);
	assert(importer::detect(binary)!! == FBX_BINARY);
	assert(importer::detect(ascii)!! == FBX_ASCII);
	importer::Options options = importer::default_options();
	options.flags = importer::MESHLETS;
	importer::Scene* want = importer::read(gltf, &options)!!;
	defer importer::free(want);
	importer::Scene* got = importer::read(binary, &options)!!;
	defer importer::free(got);
	importer::Scene* text = importer::read(ascii, &options)!!;
	defer importer::free(text);
	assert(want.mesh_count == 3 && got.mesh_count == 3 && text.mesh_count == 3);
	foreach (&mesh : want.mesh_slice())
	{
		bool found;
		foreach (&other : got.mesh_slice())
		{
			if (other.name.str_view() != mesh.name.str_view()) continue;
			found = true;
			test::@check(other.index_count == mesh.index_count, "%s: %d triangles, glTF %d", mesh.name, other.index_count / 3, mesh.index_count / 3);
			uint triangles;
			foreach (&meshlet : other.meshlet_slice())
			{
				assert(meshlet.vertex_count <= importer::MESHLET_VERTICES && meshlet.triangle_count <= importer::MESHLET_TRIANGLES);
				triangles += meshlet.triangle_count;
			}
			assert(triangles * 3 == other.index_count);
		}
		test::@check(found, "%s is not in the FBX", mesh.name);
	}
	assert(got.unit_in_metres == text.unit_in_metres);
}

fn void a_clip_library_names_its_clips() @test
{
	importer::Scene* scene = importer::read($embed("../../../Data/UnitTests/Import/Fbx/animated.fbx"))!!;
	defer importer::free(scene);
	assert(scene.animation_count == 2);
	String json = importer::clips(scene, importer::CLIPS_THIN)!!;
	assert(json.starts_with("{\"fluxion_animation\":1"));
	assert(json.contains("Wave\"") && json.contains("Bend\"") && json.contains("\"bone\":\"Mid\""));
}

macro @expect_excuse(#call, fault wanted)
{
	if (catch excuse = #call)
	{
		test::@check(excuse == wanted, "refused, but not as it should be");
	}
	else
	{
		test::@check(false, "read what it should refuse");
	}
}

fn void a_mesh_made_in_code_is_a_scene() @test
{
	// A square of two triangles, facing +z.
	float[12] positions = { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
	float[12] normals = { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
	uint[6] indices = { 0, 1, 2, 0, 2, 3 };
	importer::MeshInput input = { .vertex_count = 4, .index_count = 6, .positions = &positions, .normals = &normals, .indices = &indices };
	importer::Scene* scene = importer::mesh_scene(&input, importer::CLUSTER_LOD)!!;
	defer importer::free(scene);
	assert(scene.source == MESH && scene.mesh_count == 1);
	importer::Mesh* mesh = &scene.meshes[0];
	assert(mesh.surface_count == 1 && mesh.meshlet_count == 1 && mesh.meshlets[0].source == importer::NO_GROUP);
	indices[5] = 4;
	@expect_excuse(importer::mesh_scene(&input, importer::MESHLETS), importer::INVALID_ARGUMENT);
}

fn void a_picture_is_given_back() @test
{
	// A DDS eight texels a side of red blocks, inside the .gltf.
	char[] gltf = `{"asset":{"version":"2.0"},"images":[{"uri":"data:image/vnd-ms.dds;base64,RERTIHwAAAAHEAIACAAAAAgAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAACAAAAAEAAAARFhUMQAAAAAAAAAAAAAAAAAAAAAAAAAACBBAAAAAAAAAAAAAAAAAAAAAAAAA+AAAAAAAAAD4AAAAAAAAAPgAAAAAAAAA+AAAAAAAAA=="}]}`;
	importer::Scene* scene = importer::read(gltf)!!;
	defer importer::free(scene);
	importer::Image* picture = &scene.image_slice()[0];
	assert(picture.format == BC1_SRGB && picture.mip_count == 1 && picture.data_size == 32);
	assert(picture.data == picture.encoded + 128);
	importer::release_image(scene, 0);
	assert(picture.encoded == null && picture.data == null && picture.mip_count == 0);
	assert(picture.width == 8 && picture.format == BC1_SRGB);
}

fn void refusals_are_excuses() @test
{
	char[] nonsense = "nothing at all";
	@expect_excuse(importer::read(nonsense), importer::UNKNOWN_FORMAT);
	char[] future = "{\"asset\":{\"version\":\"3.0\"}}";
	@expect_excuse(importer::read(future), importer::UNSUPPORTED_MODEL);
}

fn void blocks_round_trip() @test
{
	char[16 * 16 * 4] pixels;
	for (uint at = 0; at < 16 * 16; at++)
	{
		pixels[at * 4] = (char)(at % 16 * 16);
		pixels[at * 4 + 1] = (char)(at % 16 * 16);
		pixels[at * 4 + 2] = (char)(at % 16 * 16);
		pixels[at * 4 + 3] = 255;
	}
	char[256] blocks;
	importer::compress(BC7, &pixels, 16, 16, &blocks)!!;
	char[16 * 16 * 4] back;
	importer::decompress(BC7, &blocks, 16, 16, &back)!!;
	uint worst;
	foreach (at, value : back)
	{
		uint apart = value > pixels[at] ? value - pixels[at] : pixels[at] - value;
		if (apart > worst) worst = apart;
	}
	test::@check(worst <= 4, "%d apart at worst on a grey ramp", worst);
	if (catch excuse = importer::compress(BC7, &pixels, 16, 16, blocks[:8]))
	{
		assert(excuse == importer::INVALID_ARGUMENT);
	}
	else
	{
		assert(false, "a short block buffer taken");
	}
}
