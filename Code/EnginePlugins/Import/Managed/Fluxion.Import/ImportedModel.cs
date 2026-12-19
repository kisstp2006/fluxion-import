// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fluxion.Import;

/// <summary>How a model is read. A <c>.gltf</c>'s buffers and pictures, and an FBX's textures, come through
/// <see cref="Fetch"/>: by the uri or path the file gives, as written there.</summary>
public sealed class ImportOptions
{
    /// <summary>Every flag but <see cref="ImportFlags.FetchImages"/>, <see cref="ImportFlags.KeepImagePixels"/> and
    /// <see cref="ImportFlags.BorrowBytes"/>, as the C core's defaults have it.</summary>
    public ImportFlags Flags { get; set; } = ImportFlags.Meshlets | ImportFlags.ClusterLod | ImportFlags.Toon |
                                             ImportFlags.DecodeImages | ImportFlags.CompressImages;

    /// <summary>Multiplies every length, after the file's own unit is made metres.</summary>
    public float Scale { get; set; } = 1;

    /// <summary>The longest side a compressed picture is kept at, halved until it fits; 0 keeps its own.</summary>
    public int MaxImageSize { get; set; }

    /// <summary>A file the model names, or null for none.</summary>
    public Func<string, byte[]?>? Fetch { get; set; }
}

/// <summary>A model read: glTF 2.0 with the Khronos material extensions, VRM 0.x and 1.0, a VRM animation, or FBX
/// 7.x, binary or text - one scene of plain data, in metres, Y up, with what is made at import. The
/// parts it hands out point into memory it owns: they are good until it is disposed.
/// <code>
/// using var model = ImportedModel.Read(File.ReadAllBytes("robot.glb"));
/// foreach (var mesh in model.Meshes) Upload(mesh.Positions, mesh.Indices, mesh.Meshlets);
/// File.WriteAllText("robot.anim", model.Clips(ClipFlags.Thin));
/// </code></summary>
public sealed unsafe class ImportedModel : IDisposable
{
    public const int AbiVersion = 1;
    /// <summary>The most vertices and triangles a meshlet has.</summary>
    public const int MeshletVertices = 64;
    public const int MeshletTriangles = 124;
    public const int HumanBoneCount = Native.HumanBoneCount;
    /// <summary>What a node, a material or a picture index holds where there is none.</summary>
    public const int None = -1;

    private Native.Scene* _scene;
    private GCHandle _borrowed;

    private ImportedModel(Native.Scene* scene, GCHandle borrowed)
    {
        _scene = scene;
        _borrowed = borrowed;
    }

    ~ImportedModel() => Release();

    /// <summary>What the first bytes say the file is, or null for neither glTF nor FBX.</summary>
    public static ModelSource? Detect(ReadOnlySpan<byte> bytes)
    {
        fixed (byte* start = bytes)
        {
            var found = Native.Detect(start, (nuint)bytes.Length);
            return found < 0 ? null : (ModelSource)found;
        }
    }

    /// <summary>Reads a model; <see cref="ImportFlags.BorrowBytes"/> keeps <paramref name="bytes"/> pinned while
    /// the model lives, rather than copying the pictures out of it.</summary>
    public static ImportedModel Read(byte[] bytes, ImportOptions? options = null)
    {
        ArgumentNullException.ThrowIfNull(bytes);
        var borrow = options is not null && options.Flags.HasFlag(ImportFlags.BorrowBytes);
        var pinned = borrow ? GCHandle.Alloc(bytes, GCHandleType.Pinned) : default;
        try
        {
            return Read(bytes, options, pinned);
        }
        catch
        {
            if (pinned.IsAllocated) pinned.Free();
            throw;
        }
    }

    /// <summary>Reads a model from bytes it does not keep.</summary>
    public static ImportedModel Read(ReadOnlySpan<byte> bytes, ImportOptions? options = null) => Read(bytes, options, default);

    private static ImportedModel Read(ReadOnlySpan<byte> bytes, ImportOptions? options, GCHandle pinned)
    {
        var native = Native.DefaultOptions();
        var fetching = default(GCHandle);
        if (options is not null)
        {
            native.Flags = (uint)options.Flags;
            if (!pinned.IsAllocated) native.Flags &= ~(uint)ImportFlags.BorrowBytes;
            native.Scale = options.Scale;
            native.MaxImageSize = (uint)Math.Max(options.MaxImageSize, 0);
            if (options.Fetch is not null)
            {
                fetching = GCHandle.Alloc(new FetchState(options.Fetch));
                native.Fetch = &FetchFile;
                native.Release = &ReleaseFile;
                native.FetchContext = (void*)GCHandle.ToIntPtr(fetching);
            }
        }
        try
        {
            Native.Scene* scene;
            fixed (byte* start = bytes) Native.Check(Native.Read(start, (nuint)bytes.Length, &native, &scene));
            return new ImportedModel(scene, pinned);
        }
        finally
        {
            if (fetching.IsAllocated) fetching.Free();
        }
    }

    /// <summary>A model of one mesh made in code, copied, with its tangents and the meshlets and cluster levels
    /// <paramref name="flags"/> asks for (<see cref="ImportFlags.Meshlets"/>, <see cref="ImportFlags.ClusterLod"/>), as
    /// a read model's are made. <paramref name="uvs"/> may be empty for none, <paramref name="surfaces"/> empty for one
    /// surface of every triangle.</summary>
    public static ImportedModel FromMesh(ReadOnlySpan<Vector3> positions, ReadOnlySpan<Vector3> normals, ReadOnlySpan<Vector2> uvs,
                                         ReadOnlySpan<uint> indices, ReadOnlySpan<MeshSurface> surfaces, ImportFlags flags)
    {
        if (normals.Length != positions.Length || (!uvs.IsEmpty && uvs.Length != positions.Length))
            throw new ArgumentException("a mesh has a normal, and a place on its pictures or none, for each vertex");
        fixed (Vector3* places = positions, turns = normals)
        fixed (Vector2* coordinates = uvs)
        fixed (uint* corners = indices)
        fixed (MeshSurface* runs = surfaces)
        {
            var input = new Native.MeshInput
            {
                VertexCount = (uint)positions.Length, IndexCount = (uint)indices.Length, SurfaceCount = (uint)surfaces.Length,
                Positions = places, Normals = turns, Uv0 = uvs.IsEmpty ? null : coordinates, Indices = corners,
                Surfaces = surfaces.IsEmpty ? null : runs,
            };
            Native.Scene* scene;
            Native.Check(Native.MeshScene(&input, (uint)flags, &scene));
            return new ImportedModel(scene, default);
        }
    }

    /// <summary>The bytes <see cref="ImportOptions.Fetch"/> gave, pinned until the core is done with them.</summary>
    private sealed class FetchState(Func<string, byte[]?> fetch)
    {
        internal readonly Func<string, byte[]?> Fetch = fetch;
        internal readonly Dictionary<nint, GCHandle> Pinned = [];
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static byte* FetchFile(void* context, byte* uri, nuint* size)
    {
        var state = (FetchState)GCHandle.FromIntPtr((nint)context).Target!;
        byte[]? bytes;
        try
        {
            bytes = state.Fetch(Native.Text(uri));
        }
        catch (IOException)
        {
            bytes = null;
        }
        if (bytes is null || bytes.Length == 0) return null;
        var handle = GCHandle.Alloc(bytes, GCHandleType.Pinned);
        var start = (byte*)handle.AddrOfPinnedObject();
        state.Pinned[(nint)start] = handle;
        *size = (nuint)bytes.Length;
        return start;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void ReleaseFile(void* context, byte* bytes, nuint size)
    {
        var state = (FetchState)GCHandle.FromIntPtr((nint)context).Target!;
        if (state.Pinned.Remove((nint)bytes, out var handle)) handle.Free();
    }

    private Native.Scene* Scene => _scene != null ? _scene : throw new ObjectDisposedException(nameof(ImportedModel));

    public ModelSource Source => Scene->Source;

    /// <summary>How long the file's unit was, in metres, before every length was made metres.</summary>
    public float UnitInMetres => Scene->UnitInMetres;

    /// <summary>Whether the file's axes were turned into Y up.</summary>
    public bool AxesConverted => Scene->AxesConverted != 0;

    public PartList<ModelNode> Nodes => new(Scene->Nodes, (int)Scene->NodeCount);
    public ReadOnlySpan<uint> Roots => new(Scene->Roots, (int)Scene->RootCount);
    public PartList<ModelMesh> Meshes => new(Scene->Meshes, (int)Scene->MeshCount);
    public PartList<ModelMaterial> Materials => new(Scene->Materials, (int)Scene->MaterialCount);
    public PartList<ModelImage> Images => new(Scene->Images, (int)Scene->ImageCount);
    public PartList<ModelSkin> Skins => new(Scene->Skins, (int)Scene->SkinCount);
    public PartList<ModelAnimation> Animations => new(Scene->Animations, (int)Scene->AnimationCount);
    public PartList<ModelCamera> Cameras => new(Scene->Cameras, (int)Scene->CameraCount);
    public PartList<ModelLight> Lights => new(Scene->Lights, (int)Scene->LightCount);

    /// <summary>A VRM's avatar, or null.</summary>
    public ModelAvatar? Avatar => Scene->Avatar == null ? null : new ModelAvatar(Scene->Avatar);

    /// <summary>A <c>.vrma</c>'s person, or null.</summary>
    public ModelMotion? Motion => Scene->Motion == null ? null : new ModelMotion(Scene->Motion);

    /// <summary>The file's extras and extensions as JSON text, or null.</summary>
    public string? Extras => Native.TextOrNull(Scene->Extras);

    /// <summary>What was left out or does not hold, a line each.</summary>
    public string[] Notes
    {
        get
        {
            var notes = new string[Scene->NoteCount];
            for (var at = 0; at < notes.Length; at++) notes[at] = Native.Text(Scene->Notes[at]);
            return notes;
        }
    }

    /// <summary>Meshlets, their levels and toon data for one mesh, where reading did not make them already.</summary>
    public void ProcessMesh(int index, ImportFlags flags) =>
        Native.Check(Native.ProcessMesh(Scene, CheckedIndex(index, Scene->MeshCount), (uint)flags));

    /// <summary>One picture decoded and compressed, where reading did not do it already.</summary>
    public void ProcessImage(int index, ImportFlags flags, int maxSize = 0) =>
        Native.Check(Native.ProcessImage(Scene, CheckedIndex(index, Scene->ImageCount), (uint)flags, (uint)Math.Max(maxSize, 0)));

    /// <summary>Gives back one picture's memory once what is needed of it has been taken: its
    /// <see cref="ModelImage.Encoded"/>, <see cref="ModelImage.Pixels"/> and <see cref="ModelImage.Data"/> are empty
    /// after, with no mips, while its name, size and format stay. Not while the picture is processed, nor during
    /// <see cref="FinishToon"/> or <see cref="Clips"/>.</summary>
    public void ReleaseImage(int index) => Native.ReleaseImage(Scene, CheckedIndex(index, Scene->ImageCount));

    /// <summary>Finds an avatar's head once every mesh has its toon data.</summary>
    public void FinishToon() => Native.FinishToon(Scene);

    /// <summary>The scene's animations as an <c>.anim</c> library's text: bone, morph, humanoid and expression
    /// tracks, a clip an animation or an FBX stack. <paramref name="humanBones"/> names a person's bones for
    /// <see cref="ClipFlags.Humanoid"/>, a node each in <see cref="HumanBoneName"/>'s order; empty for the avatar's.</summary>
    public string Clips(ClipFlags flags = ClipFlags.None, ReadOnlySpan<int> humanBones = default)
    {
        if (!humanBones.IsEmpty && humanBones.Length != HumanBoneCount) throw new ArgumentException($"a node for each of the {HumanBoneCount} bones", nameof(humanBones));
        byte* json;
        nuint length;
        fixed (int* bones = humanBones) Native.Check(Native.Clips(Scene, (uint)flags, humanBones.IsEmpty ? null : bones, &json, &length));
        return System.Text.Encoding.UTF8.GetString(json, (int)length);
    }

    private static uint CheckedIndex(int index, uint count) =>
        (uint)index < count ? (uint)index : throw new ArgumentOutOfRangeException(nameof(index), index, $"{count} of them");

    public void Dispose()
    {
        Release();
        GC.SuppressFinalize(this);
    }

    private void Release()
    {
        if (_scene != null)
        {
            Native.Free(_scene);
            _scene = null;
        }
        if (_borrowed.IsAllocated) _borrowed.Free();
    }

    // ------------------------------------------------------------ pictures alone

    /// <summary>The bytes one level of a picture takes in <paramref name="format"/>.</summary>
    public static long CompressedSize(TextureFormat format, int width, int height) =>
        (long)Native.CompressedSize(format, (uint)width, (uint)height);

    /// <summary>RGBA8 rows (RGBA32F for BC6H) into blocks; <paramref name="blocks"/> holds
    /// <see cref="CompressedSize"/> bytes.</summary>
    public static void Compress<TPixel>(TextureFormat format, ReadOnlySpan<TPixel> pixels, int width, int height, Span<byte> blocks)
        where TPixel : unmanaged
    {
        var pixelBytes = format == TextureFormat.Bc6h ? 16 : 4;
        if ((long)pixels.Length * sizeof(TPixel) < (long)width * height * pixelBytes || blocks.Length < CompressedSize(format, width, height))
            throw new ImportException(ImportStatus.InvalidArgument);
        fixed (TPixel* from = pixels)
        fixed (byte* to = blocks) Native.Check(Native.Compress(format, from, (uint)width, (uint)height, to));
    }

    /// <summary>The other way, for checking.</summary>
    public static void Decompress<TPixel>(TextureFormat format, ReadOnlySpan<byte> blocks, int width, int height, Span<TPixel> pixels)
        where TPixel : unmanaged
    {
        var pixelBytes = format == TextureFormat.Bc6h ? 16 : 4;
        if ((long)pixels.Length * sizeof(TPixel) < (long)width * height * pixelBytes || blocks.Length < CompressedSize(format, width, height))
            throw new ImportException(ImportStatus.InvalidArgument);
        fixed (byte* from = blocks)
        fixed (TPixel* to = pixels) Native.Check(Native.Decompress(format, from, (uint)width, (uint)height, to));
    }

    /// <summary>VRM 1.0's name for a person's bone, <c>leftUpperArm</c>; "" past the last.</summary>
    public static string HumanBoneName(int bone) => Native.Text(Native.HumanBoneName((uint)bone));

    /// <summary>VRM 1.0's name for an expression preset, <c>blinkLeft</c>; "" past the last.</summary>
    public static string PresetName(int preset) => Native.Text(Native.PresetName((uint)preset));

    /// <summary>The C library's ABI version, <see cref="AbiVersion"/> when it is the one this was built for.</summary>
    public static uint LibraryAbiVersion => Native.AbiVersion();
}
