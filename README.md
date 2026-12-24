# Fluxion Import

Models, read once, when a project brings them in. A C core, with APIs for C#
(.NET 10) and C3.

| Reads | What it is |
| --- | --- |
| glTF 2.0 | `.gltf` with its files beside it, or `.glb`; the Khronos material extensions - unlit, emissive strength, IOR, specular, clearcoat, sheen, transmission, volume, iridescence, anisotropy, dispersion - and texture transforms. |
| VRM 0.x and 1.0 | An avatar: which node is which of a person's bones, its expressions, where it looks, its springs and colliders, its constraints, its licence, and MToon materials. |
| VRM animation | A `.vrma`: a person's motion, to play on any avatar. |
| FBX 7.x | Binary and ASCII, read here rather than through an SDK: meshes, materials and their textures, skins, blend shapes, and each animation stack as a clip. |

Whatever came in comes out as one scene of plain data - nodes, meshes in
vertex streams with their surfaces and morphs, materials, pictures, skins,
animations, cameras, lights - in metres, Y up. An FBX's unit and axes are
turned into those.

What a renderer and an animator need is made at import, so a game never does
it while it runs:

| Made | |
| --- | --- |
| Meshlets | At most 64 vertices and 124 triangles of one surface, with a bounding sphere and a cone for culling. |
| Cluster levels | Meshlets grouped with the neighbours they share the most corners with until a group has triangles enough to halve, simplified together - across hard edges, flat normals and blend shapes, keeping the pictures' seams - and cut again, level after level, each with its error, a distance rising as it coarsens, and the group it was made from, so a renderer can stream a group at a time; a group that will not simplify is tried again with others at the next level. |
| Toon data | Outline normals smoothed across seams, an avatar's face, face details, hair and body told apart, its head fitted with an ellipsoid and the face's normals bent round it. |
| Pictures | Decoded, mipped and compressed: colour and data to BC7, a normal map to BC5, light past one to BC6H; halved until they fit a size, where one is given. A DDS picture's BC1, BC3, BC4, BC5, BC6H or BC7 blocks are kept as they are, with its mips. |
| Clips | The animations as an `.anim` library, the same kind of asset as one keyed by hand: bone, morph, humanoid and expression tracks, a cubic spline sampled into straight keys, and the keys a straight line would give dropped where asked. |

```c
fx_import_options options = fx_import_default_options();
fx_import_scene *scene;
if (fx_import_read(bytes, size, &options, &scene) == FX_IMPORT_OK) {
    for (uint32_t at = 0; at < scene->mesh_count; at++) upload(&scene->meshes[at]);
    const char *clips;
    size_t length;
    fx_import_clips(scene, FX_IMPORT_CLIPS_THIN, NULL, &clips, &length);   // the .anim library's text
    fx_import_free(scene);
}
```

**One read, then work by part.** `fx_import_read` reads the file and, with
the default flags, makes everything above for it. An editor that shows a
model before its pictures are compressed reads it with fewer flags and calls
`fx_import_process_mesh` and `fx_import_process_image` for each part later,
on as many threads as it likes - each part is its own - then
`fx_import_finish_toon` once every mesh has its toon data.

**A mesh made in code gets the same.** `fx_import_mesh_scene` takes its
positions, normals, coordinates, triangles and surfaces and gives back a scene
of that one mesh, with its tangents, meshlets and cluster levels.

**Everything a scene holds is in one arena**, freed with it. A picture inside
the file is copied out of the bytes it was read from, unless
`FX_IMPORT_BORROW_BYTES` says those bytes outlive the scene; a picture fetched
beside it is copied once, and a DDS picture's blocks are pointed at inside its
file. `fx_import_release_image` gives a picture's bytes back early, once a
renderer has made its own of them.

**Files beside the model come through the caller.** A `.gltf`'s buffers and
pictures, and an FBX's textures, are asked of `fetch` by the uri or path the
file gives; the library opens nothing itself.

**A person's clips play on any avatar.** A `.vrma`'s bones are keyed in a
person's space, by VRM 1.0's names, and its expressions become expression
tracks. With `FX_IMPORT_CLIPS_HUMANOID` so are an avatar's own animations, or
those of the nodes a caller names as a person's bones - a Mixamo rig's, say.
Otherwise a bone's track is keyed by the bone's name, and a node's by its
own.

## From C#, and from C3

| Path | What it is |
| --- | --- |
| `Code/EnginePlugins/Import/fluxion_import.h` | The C API. |
| `Code/EnginePlugins/Import/Implementation/` | The C core: C11, compiled with Fluxion Image's decoders. |
| `Code/EnginePlugins/Import/C3/` | The C3 module, `fluxion::importer`. |
| `Code/EnginePlugins/Import/Managed/` | The C# binding, `Fluxion.Import`. |
| `UnitTests/EnginePluginsTest/Import/` | The C, C3 and C# tests. |
| `bench/` | The benchmark, `zig build bench`. |
| `Tools/` | The Blender script that writes the FBX test set, and the tool that writes an ASCII FBX from a binary one. |
| `Data/UnitTests/Import/` | The tests' fixed inputs. |

`zig build native` builds the shared library (`fluxion_import.dll`,
`libfluxion_import.so`, `.dylib`) and a static one, with the header. The C#
binding loads the shared one:

```csharp
using Fluxion.Import;

using var model = ImportedModel.Read(File.ReadAllBytes("robot.glb"));
foreach (var mesh in model.Meshes)
    Upload(mesh.Positions, mesh.Normals, mesh.Indices, mesh.Meshlets, mesh.MeshletGroups);
foreach (var image in model.Images)
    for (var level = 0; level < image.MipCount; level++) UploadMip(image.Format, image.Mip(level));
File.WriteAllText("robot.anim", model.Clips(ClipFlags.Thin));
```

The parts it hands out - `ModelMesh`, `ModelMaterial`, `ModelImage` and the
rest - point into the scene, and their spans are the core's own memory:
nothing is copied, and they are good until the model is disposed. A refusal
throws `ImportException`, whose `Status` is the core's. It is ready for
NativeAOT.

The C3 module, linked against the static library, gives a status back as a
fault:

```c3
importer::Scene* scene = importer::read(bytes)!;
defer importer::free(scene);
foreach (&mesh : scene.mesh_slice()) { ... }
String clips = importer::clips(scene, importer::CLIPS_THIN)!;
```

On Windows c3c links with the MSVC toolchain, and `zig build test-c3` builds
the static library for it.

## How fast

Against the Zig engine's importer this one replaced, on its sample models and
a VRM 1.0 avatar with 41 pictures, on the same machine (milliseconds, the
median; `zig build bench` here, `zig build bench-import` in the engine):

| | Read, Zig | Read, here | Pictures decoded, Zig | Here |
| --- | --- | --- | --- | --- |
| PlayerCharacter | 19.8 | 12.7 | 168.3 | 162.2 |
| FuntimeFreddy | 122.7 | 110.1 | | |
| FuntimeAuditorium | 23.8 | 17.9 | 896.9 | 822.2 |
| The avatar | 49.7 | 43.4 | 269.3 | 250.2 |

Every model gives the same meshes, bones and materials as before: the
benchmark writes a summary of each, and the two importers' summaries are the
same.

The rest is work the Zig importer did not do at import, so there is nothing
to set it beside. It was measured again once the cluster levels simplified
across flat normals, hard edges and blend shapes, on the same machine while
other builds ran - reading took about a third longer than in the table above,
so these are high - with Lumberyard Bistro's exterior, an FBX of 2.8 million
triangles, beside them:

| | Meshlets | Levels and toon data | Pictures with mips | Compressed |
| --- | --- | --- | --- | --- |
| PlayerCharacter | 149.2 | 1107.4 | 467.3 | 3604.8 |
| FuntimeFreddy | 342.0 | 2662.4 | | |
| FuntimeAuditorium | 83.6 | 939.6 | 1964.7 | 13969.9 |
| Bistro, exterior | 1224.5 | 13799.4 | | |

The levels take about half as long again as they did before 0.2.1, which
groups meshlets by the corners they share and tries a group that will not
simplify again with others, so that the levels go on down to a handful of
meshlets where they used to stop at the first group stuck; trying again is
not what costs, as levels made without it take as long.

That is one thread. Each mesh's levels are work of its own:
`fx_import_process_mesh` makes them for as many meshes at once as there are
threads to give it.

## What it does not do

- **BC7 uses mode 6 alone, and BC6H mode 11 alone**: one line of colours a
  block. A block of two hard colours and a third loses the third, and a BC6H
  block that runs down to black is coarse near it. The pictures are made once,
  at import; the other modes are where to look if one shows.
- **Cluster levels keep the pictures' seams and a skin's joints.** Each side
  of a seam moves only along it, onto its own side, and vertices whose
  strongest bones differ are never joined, so a mesh cut into many small
  charts halves more slowly. A mesh with blend shapes keeps what they move
  far, at the cost of fewer triangles taken off there.
- **A DDS picture is never decoded.** A cube map, a volume, DXT3 and
  uncompressed DDS are left out with a note, and a normal map is kept as it
  is stored, whichever way its green points.
- **A picture that is a normal map in one material and a colour in another**
  is kept as a colour, and a note says so.

`fx_import_scene.notes` lists what was left out of a model, a line each.

## The tests

`zig build test` runs the C API from C. Most of its models are written by
the tests themselves - a glTF with a data URI, a `.glb` with a skin, a morph,
an animation and a PNG picture, a grid for the cluster levels written smooth,
flat, with a seam and with a morph, a mesh made in code, DDS pictures, a VRM
1.0 avatar with a face, a `.vrma`, and an FBX box written as binary and as
ASCII - so what they check is the importer against the formats. The pictures
go through BC7, BC5 and BC6H and back.

Blender's FBX test set is in `Data/UnitTests/Import/Fbx`: a static scene, a
skinned arm, a mesh with blend shapes and a rig with two animation stacks,
each as Blender's binary FBX, as ASCII, and as Blender's glTF of the same
scene. The tests read all three and find the same meshes, materials, bones,
blend shapes and clips. `Tools/make_fbx_set.py` writes the set again:

```bash
blender --background --factory-startup --python Tools/make_fbx_set.py -- Data/UnitTests/Import/Fbx
```

`zig build test-managed` runs the C# binding's tests against the shared
library - they pass published with NativeAOT as well - and `zig build
test-c3` the C3 module's against the static one. An avatar of one's own,
named by `FLUXION_TEST_VRM`, is read by the C and C# tests too; none is
kept here.

## Where it sits

`MIT OR Apache-2.0`, at your option, as every Fluxion library is. Fluxion
Engine's Import plugin uses it to bring models into a project, and hands what
it makes to the asset database by UUID.

## Build

```bash
zig build test          # the C API, from C
zig build test-managed  # the C# binding, against the shared library (needs the .NET 10 SDK)
zig build test-c3       # the C3 module, against the static library (-Dc3c=<path> if c3c is not on PATH)
zig build native        # the shared and static libraries, and the header
zig build bench -- [--summary <dir>] [--runs <n>] <model>...
zig build bench -- --fbx <file.fbx> <file.glb>   # an FBX set beside Blender's glTF of it
```

The C core is compiled optimised even in a Debug build. `-Dc-debug=true`
compiles it at -O0 with UBSan, for stepping through it.

On an x86-64 computer it is built for processors with AVX2 and FMA (x86-64-v3),
whichever computer that is. `-Dcpu=` names another, `-Dcpu=native` its own; with
`-Dtarget=` alone it is the plainest of that kind.

## Licence

MIT OR Apache-2.0, at your option. See `LICENSE-MIT` and `LICENSE-APACHE`.
