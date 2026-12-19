// SPDX-License-Identifier: MIT OR Apache-2.0
// The C# binding against Blender's FBX test set and what the C tests check,
// on JIT (`zig build test-managed`) and NativeAOT (`dotnet publish -p:PublishAot=true`).
// An avatar of one's own is read when FLUXION_TEST_VRM names it.
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Fluxion.Import;

const string AvatarVariable = "FLUXION_TEST_VRM";
const int RampSize = 16;
const int RampStep = 16;
const int OpaqueAlpha = 255;
const int RampTolerance = 4;
const float BindTolerance = 1e-4f;

int failures = 0;
var data = Path.Combine(AppContext.BaseDirectory, "Data");

void True(bool condition, string what)
{
    if (condition) return;
    Console.Error.WriteLine($"failed: {what}");
    failures++;
}

// Each joint's inverse bind, times its bone where the nodes have it at rest, puts the mesh where its node is: a skin at
// rest bends nothing.
void BindsAtRest(ImportedModel model, string file)
{
    var nodes = model.Nodes;
    Matrix4x4 Global(int node)
    {
        var placed = nodes[node].LocalMatrix;
        for (var above = nodes[node].Parent; above >= 0; above = nodes[above].Parent) placed *= nodes[above].LocalMatrix;
        return placed;
    }
    for (var node = 0; node < nodes.Count; node++)
    {
        if (nodes[node].Skin < 0) continue;
        var skin = model.Skins[nodes[node].Skin];
        var mesh = Global(node);
        var size = MathF.Max(1, Largest(mesh));
        for (var joint = 0; joint < skin.Joints.Length; joint++)
        {
            var off = Largest(skin.InverseBinds[joint] * Global((int)skin.Joints[joint]) - mesh);
            True(off <= BindTolerance * size, $"{file}: joint {joint}'s inverse bind at rest puts the mesh {off} off its node");
        }
    }
}

static float Largest(Matrix4x4 matrix)
{
    var largest = 0f;
    foreach (var value in MemoryMarshal.CreateReadOnlySpan(ref Unsafe.As<Matrix4x4, float>(ref matrix), 16)) largest = MathF.Max(largest, MathF.Abs(value));
    return largest;
}

void Throws(ImportStatus status, Action action, string what)
{
    try
    {
        action();
        True(false, $"{what}: nothing thrown");
    }
    catch (ImportException refused)
    {
        True(refused.Status == status, $"{what}: {refused.Status}, not {status}");
    }
}

byte[] Load(string name) => File.ReadAllBytes(Path.Combine(data, name));

// What the C compiler makes of the header: sizes the public structs must have.
{
    True(Unsafe.SizeOf<TextureRef>() == 32, "TextureRef is fx_import_texture_ref");
    True(Unsafe.SizeOf<MeshSurface>() == 16, "MeshSurface is fx_import_surface");
    True(Unsafe.SizeOf<MorphDelta>() == 28, "MorphDelta is fx_import_morph_delta");
    True(Unsafe.SizeOf<Meshlet>() == 128, "Meshlet is fx_import_meshlet");
    True(Unsafe.SizeOf<MeshletGroup>() == 32, "MeshletGroup is fx_import_meshlet_group");
    True(Unsafe.SizeOf<MtoonMaterial>() == 452, "MtoonMaterial is fx_import_mtoon");
    // fx_import_material: a name, these, its MToon at 712 and its extras.
    True(8 + Unsafe.SizeOf<PbrMaterial>() == 712, "PbrMaterial is fx_import_material's values");
    True(Unsafe.SizeOf<BoneRest>() == 40, "BoneRest is ten floats");
    True(Unsafe.SizeOf<HeadShape>() == 44, "HeadShape is fx_import_head");
    True(ImportedModel.LibraryAbiVersion == ImportedModel.AbiVersion, "ABI version");
    True(ImportedModel.HumanBoneName(18) == "leftUpperArm", "a person's bone by name");
    True(ImportedModel.PresetName(11) == "blinkLeft", "a preset by name");
    True(ImportedModel.HumanBoneName(ImportedModel.HumanBoneCount) == "", "past the last bone");
}

// The three encodings Blender wrote of one scene read as one.
foreach (var scene in new[] { "static", "skinned", "morphs", "animated" })
{
    var options = new ImportOptions { Flags = ImportFlags.Meshlets };
    using var gltf = ImportedModel.Read(Load(scene + ".glb"), options);
    BindsAtRest(gltf, scene + ".glb");
    foreach (var file in new[] { scene + ".fbx", scene + "_ascii.fbx" })
    {
        var bytes = Load(file);
        True(ImportedModel.Detect(bytes) == (file.Contains("_ascii") ? ModelSource.FbxAscii : ModelSource.FbxBinary), $"{file}: kind");
        using var fbx = ImportedModel.Read(bytes, options);
        True(fbx.Meshes.Count == gltf.Meshes.Count, $"{file}: {fbx.Meshes.Count} meshes, glTF {gltf.Meshes.Count}");
        foreach (var mesh in gltf.Meshes)
        {
            var found = false;
            foreach (var other in fbx.Meshes)
            {
                if (other.Name != mesh.Name) continue;
                found = true;
                True(other.Indices.Length == mesh.Indices.Length, $"{file} {mesh.Name}: {other.Indices.Length / 3} triangles, glTF {mesh.Indices.Length / 3}");
                True(other.Morphs.Count == mesh.Morphs.Count, $"{file} {mesh.Name}: {other.Morphs.Count} morphs, glTF {mesh.Morphs.Count}");
                for (var at = 0; at < Math.Min(other.Morphs.Count, mesh.Morphs.Count); at++)
                    True(other.Morphs[at].Name == mesh.Morphs[at].Name, $"{file} {mesh.Name}: morph {other.Morphs[at].Name}, glTF {mesh.Morphs[at].Name}");
                True(other.Joints.IsEmpty == mesh.Joints.IsEmpty, $"{file} {mesh.Name}: skinned in one only");
                var triangles = 0;
                foreach (var meshlet in other.Meshlets)
                {
                    True(meshlet.VertexCount <= ImportedModel.MeshletVertices && meshlet.TriangleCount <= ImportedModel.MeshletTriangles, $"{file}: a meshlet too large");
                    triangles += (int)meshlet.TriangleCount;
                }
                True(triangles * 3 == other.Indices.Length, $"{file} {mesh.Name}: meshlets hold {triangles} triangles");
            }
            True(found, $"{file}: no mesh {mesh.Name}");
        }
        True(fbx.Skins.Count == gltf.Skins.Count, $"{file}: {fbx.Skins.Count} skins, glTF {gltf.Skins.Count}");
        for (var at = 0; at < Math.Min(fbx.Skins.Count, gltf.Skins.Count); at++)
        {
            var skin = fbx.Skins[at];
            True(skin.Joints.Length == gltf.Skins[at].Joints.Length, $"{file}: {skin.Joints.Length} joints, glTF {gltf.Skins[at].Joints.Length}");
            True(skin.InverseBinds.Length == skin.Joints.Length && skin.BoneRests.Length == skin.Joints.Length, $"{file}: a bone each");
            foreach (var joint in skin.Joints) True(joint < fbx.Nodes.Count, $"{file}: a joint past the nodes");
        }
        BindsAtRest(fbx, file);
        foreach (var material in gltf.Materials)
        {
            var found = false;
            foreach (var other in fbx.Materials) found |= other.Name == material.Name;
            True(found, $"{file}: no material {material.Name}");
        }
    }
}

// An FBX's stacks are named clips of an .anim library, bones by name.
{
    using var model = ImportedModel.Read(Load("animated.fbx"));
    True(model.Animations.Count == 2, $"{model.Animations.Count} stacks");
    foreach (var animation in model.Animations)
    {
        True(animation.Duration > 0 && animation.Channels.Count > 0, $"{animation.Name}: empty");
        foreach (var channel in animation.Channels)
            True(channel.Values.Length == channel.Times.Length * channel.Width, $"{animation.Name}: a key's values");
    }
    var clips = model.Clips(ClipFlags.Thin);
    True(clips.StartsWith("{\"fluxion_animation\":1", StringComparison.Ordinal), "an .anim library");
    True(clips.Contains("Wave\"") && clips.Contains("Bend\"") && clips.Contains("\"bone\":\"Mid\""), "clips named, bones by name");
    var looping = model.Clips(ClipFlags.Loop);
    True(looping.Contains("\"loop\":\"repeat\""), "looping clips");
    True(clips.Length < looping.Length, "thinning drops keys");
}

// A .gltf whose buffer is beside it, read through Fetch, and the bytes released.
{
    var positions = new float[] { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    var buffer = new byte[positions.Length * sizeof(float)];
    Buffer.BlockCopy(positions, 0, buffer, 0, buffer.Length);
    var json = $$$"""
        {"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"Tri","mesh":0}],
         "meshes":[{"name":"Tri","primitives":[{"attributes":{"POSITION":0}}]}],
         "buffers":[{"uri":"tri%20one.bin","byteLength":{{{buffer.Length}}}}],
         "bufferViews":[{"buffer":0,"byteLength":{{{buffer.Length}}}}],
         "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}]}
        """;
    var asked = new List<string>();
    var options = new ImportOptions
    {
        Flags = ImportFlags.Meshlets,
        Fetch = uri =>
        {
            asked.Add(uri);
            return uri == "tri one.bin" ? buffer : null;
        },
    };
    using var model = ImportedModel.Read(Encoding.UTF8.GetBytes(json), options);
    True(asked.Count == 1, $"{asked.Count} files asked for, as {string.Join(", ", asked)}");
    True(model.Source == ModelSource.Gltf && model.Meshes.Count == 1, "a .gltf read");
    var mesh = model.Meshes[0];
    True(mesh.Positions.Length == 3 && mesh.Positions[1] == new Vector3(1, 0, 0), "positions through Fetch");
    True(mesh.Normals.Length == 3 && MathF.Abs(mesh.Normals[0].Z - 1) < 1e-5f, "flat normals made");
    True(model.Nodes[0].Name == "Tri" && model.Nodes[0].Mesh == 0 && model.Roots.Length == 1, "the node");
    True(mesh.Meshlets.Length == 1 && mesh.MeshletTriangles.Length == 3, "one meshlet");
    using var borrowed = ImportedModel.Read(Encoding.UTF8.GetBytes(json), new ImportOptions { Flags = ImportFlags.BorrowBytes, Fetch = options.Fetch });
    True(borrowed.Meshes[0].Positions[2] == new Vector3(0, 1, 0), "a model read from borrowed bytes");
}

// A DDS picture inside a .gltf: its blocks inside its file, then given back, its size and format kept.
{
    const string Dds = "RERTIHwAAAAHEAIACAAAAAgAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAACAAAAAEAAAARFhUMQAA" +
                       "AAAAAAAAAAAAAAAAAAAAAAAACBBAAAAAAAAAAAAAAAAAAAAAAAAA+AAAAAAAAAD4AAAAAAAAAPgAAAAAAAAA+AAAAAAAAA==";
    var json = $$"""{"asset":{"version":"2.0"},"images":[{"uri":"data:image/vnd-ms.dds;base64,{{Dds}}"}]}""";
    using var model = ImportedModel.Read(Encoding.UTF8.GetBytes(json));
    var picture = model.Images[0];
    True(picture.Format == TextureFormat.Bc1Srgb && picture.MipCount == 1 && picture.Data.SequenceEqual(picture.Encoded[^32..]), "a DDS picture's blocks in its file");
    model.ReleaseImage(0);
    True(picture.Encoded.IsEmpty && picture.Data.IsEmpty && picture.Pixels.IsEmpty && picture.MipCount == 0, "a picture given back");
    True(picture.Width == 8 && picture.Height == 8 && picture.Format == TextureFormat.Bc1Srgb, "its size and format kept");
    try
    {
        model.ReleaseImage(1);
        True(false, "a picture past the last given back");
    }
    catch (ArgumentOutOfRangeException)
    {
    }
}

// A mesh made in code - a sphere, as the engine makes one - with its cluster levels: every coarser meshlet made from a
// group a level finer, with an error above that group's, and refusals of what makes no mesh.
{
    const int Segments = 64, Rings = 32;
    var positions = new Vector3[(Segments + 1) * (Rings + 1)];
    var uvs = new Vector2[positions.Length];
    for (var ring = 0; ring <= Rings; ring++)
        for (var segment = 0; segment <= Segments; segment++)
        {
            float polar = MathF.PI * ring / Rings, azimuth = 2 * MathF.PI * segment / Segments;
            positions[ring * (Segments + 1) + segment] = new Vector3(MathF.Sin(polar) * MathF.Cos(azimuth), MathF.Cos(polar), MathF.Sin(polar) * MathF.Sin(azimuth));
            uvs[ring * (Segments + 1) + segment] = new Vector2((float)segment / Segments, (float)ring / Rings);
        }
    var indices = new List<uint>();
    for (var ring = 0; ring < Rings; ring++)
        for (var segment = 0; segment < Segments; segment++)
        {
            uint corner = (uint)(ring * (Segments + 1) + segment), below = corner + Segments + 1;
            indices.AddRange([corner, below, corner + 1, corner + 1, below, below + 1]);
        }
    using var model = ImportedModel.FromMesh(positions, positions, uvs, indices.ToArray(), [], ImportFlags.ClusterLod);
    True(model.Source == ModelSource.Mesh && model.Meshes.Count == 1 && model.Nodes.Count == 0, "a mesh made in code is a scene of one mesh");
    var mesh = model.Meshes[0];
    True(mesh.Surfaces.Length == 1 && mesh.Surfaces[0].IndexCount == indices.Count && mesh.Surfaces[0].Material == ImportedModel.None, "one surface");
    True(mesh.Tangents.Length == positions.Length && mesh.LodLevelCount >= 4, $"tangents and {mesh.LodLevelCount} levels");
    var groups = mesh.MeshletGroups;
    var sourced = 0;
    foreach (var meshlet in mesh.Meshlets)
    {
        if (meshlet.Level == 0)
        {
            True(meshlet.Source == Meshlet.NoGroup, "a finest meshlet comes from no group");
            continue;
        }
        var source = groups[(int)meshlet.Source];
        sourced += source.Level + 1 == meshlet.Level && source.Error == meshlet.LodError && source.Error < groups[(int)meshlet.Group].Error ? 1 : 0;
    }
    True(sourced == mesh.Meshlets.Length - mesh.Meshlets.ToArray().Count(meshlet => meshlet.Level == 0), "each coarser meshlet's source");
    Throws(ImportStatus.InvalidArgument, () => ImportedModel.FromMesh(positions, positions, uvs, [0, 1, (uint)positions.Length], [], ImportFlags.Meshlets),
           "a corner past the vertices");
    try
    {
        ImportedModel.FromMesh(positions, positions.AsSpan(1), [], [0, 1, 2], [], ImportFlags.Meshlets).Dispose();
        True(false, "normals short of the vertices");
    }
    catch (ArgumentException)
    {
    }
}

// Refusals.
{
    Throws(ImportStatus.UnknownFormat, () => ImportedModel.Read("nothing at all"u8), "nonsense");
    Throws(ImportStatus.UnsupportedModel, () => ImportedModel.Read("{\"asset\":{\"version\":\"3.0\"}}"u8), "glTF 3.0");
    True(ImportedModel.Detect("nothing at all"u8) is null, "nonsense has no kind");
    using var model = ImportedModel.Read(Load("static.glb"));
    try
    {
        model.ProcessMesh(model.Meshes.Count, ImportFlags.Meshlets);
        True(false, "a mesh past the last");
    }
    catch (ArgumentOutOfRangeException)
    {
    }
    model.Dispose();
    try
    {
        _ = model.Meshes;
        True(false, "a disposed model read");
    }
    catch (ObjectDisposedException)
    {
    }
}

// A grey ramp through BC7 and back.
{
    var pixels = new byte[RampSize * RampSize * 4];
    for (var at = 0; at < RampSize * RampSize; at++)
    {
        var grey = (byte)(at % RampSize * RampStep);
        pixels[at * 4] = pixels[at * 4 + 1] = pixels[at * 4 + 2] = grey;
        pixels[at * 4 + 3] = OpaqueAlpha;
    }
    var blocks = new byte[ImportedModel.CompressedSize(TextureFormat.Bc7, RampSize, RampSize)];
    ImportedModel.Compress<byte>(TextureFormat.Bc7, pixels, RampSize, RampSize, blocks);
    var back = new byte[pixels.Length];
    ImportedModel.Decompress<byte>(TextureFormat.Bc7, blocks, RampSize, RampSize, back);
    var worst = 0;
    for (var at = 0; at < pixels.Length; at++) worst = Math.Max(worst, Math.Abs(pixels[at] - back[at]));
    True(worst <= RampTolerance, $"{worst} apart at worst on a grey ramp");
    Throws(ImportStatus.InvalidArgument, () => ImportedModel.Compress<byte>(TextureFormat.Bc7, pixels, RampSize, RampSize, blocks.AsSpan(0, 8)), "a short block buffer");
}

// An avatar of one's own, named from outside.
if (Environment.GetEnvironmentVariable(AvatarVariable) is { Length: > 0 } avatarFile)
{
    using var model = ImportedModel.Read(File.ReadAllBytes(avatarFile));
    True(model.Avatar is not null, "an avatar");
    if (model.Avatar is { } avatar)
    {
        True(avatar.HumanBones[0] >= 0 && avatar.HumanBones[5] >= 0, "hips and head");
        True(avatar.Head.Found != 0, "the head's ellipsoid");
        True(avatar.Expressions.Count > 0, "expressions");
    }
    var compressed = 0;
    foreach (var image in model.Images) compressed += image.MipCount > 0 && !image.Mip(0).IsEmpty ? 1 : 0;
    True(compressed == model.Images.Count, $"{compressed} of {model.Images.Count} pictures compressed");
    var toon = 0;
    foreach (var material in model.Materials) toon += material.HasMtoon ? 1 : 0;
    True(toon > 0, "MToon materials");
    Console.WriteLine($"{model.Meshes.Count} meshes, {model.Materials.Count} materials, {model.Images.Count} pictures, {model.Skins.Count} skins read from the avatar");
}
else
{
    Console.WriteLine($"no avatar of one's own: {AvatarVariable} is not set");
}

if (failures > 0)
{
    Console.Error.WriteLine($"{failures} failed");
    return 1;
}
Console.WriteLine("Fluxion.Import: all passed");
return 0;
