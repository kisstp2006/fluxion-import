// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fluxion.Import;

/// <summary>The C core's API, as Code/EnginePlugins/Import/fluxion_import.h declares it. The structs the public API
/// hands out as they are (<see cref="Meshlet"/>, <see cref="MtoonMaterial"/> and the rest) are mirrored there; these
/// are the ones it reads through.</summary>
internal static unsafe partial class Native
{
    private const string Library = "fluxion_import";

    [StructLayout(LayoutKind.Sequential)]
    internal struct Options
    {
        internal uint Flags;
        internal float Scale;
        internal uint MaxImageSize;
        internal delegate* unmanaged[Cdecl]<void*, byte*, nuint*, byte*> Fetch;
        internal delegate* unmanaged[Cdecl]<void*, byte*, nuint, void> Release;
        internal void* FetchContext;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Node
    {
        internal byte* Name;
        internal int Parent;
        internal uint ChildCount;
        internal uint* Children;
        internal Vector3 Translation;
        internal Quaternion Rotation;
        internal Vector3 Scale;
        internal int Mesh;
        internal int Skin;
        internal int Camera;
        internal int Light;
        internal uint WeightCount;
        internal float* Weights;
        internal byte* Extras;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Morph
    {
        internal byte* Name;
        internal float Weight;
        internal uint DeltaCount;
        internal MorphDelta* Deltas;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Mesh
    {
        internal byte* Name;
        internal uint VertexCount;
        internal uint IndexCount;
        internal uint SurfaceCount;
        internal uint MorphCount;
        internal Vector3* Positions;
        internal Vector3* Normals;
        internal Vector4* Tangents;
        internal Vector2* Uv0;
        internal Vector2* Uv1;
        internal Vector4* Colors;
        internal ushort* Joints;
        internal Vector4* Weights;
        internal uint* Indices;
        internal MeshSurface* Surfaces;
        internal Morph* Morphs;
        internal Vector3 BoundsMin;
        internal Vector3 BoundsMax;
        internal uint MeshletCount;
        internal uint MeshletVertexCount;
        internal uint MeshletTriangleCount;
        internal uint MeshletGroupCount;
        internal uint LodLevelCount;
        internal uint Reserved;
        internal Meshlet* Meshlets;
        internal uint* MeshletVertices;
        internal byte* MeshletTriangles;
        internal MeshletGroup* MeshletGroups;
        internal Vector3* OutlineNormals;
        internal Vector3* FaceNormals;
        internal byte* Extras;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Material
    {
        internal byte* Name;
        internal PbrMaterial Pbr;
        internal MtoonMaterial* Mtoon;
        internal byte* Extras;
    }

    [InlineArray(MaxMips)]
    internal struct MipTable
    {
        private uint _first;
    }

    internal const int MaxMips = 16;

    [StructLayout(LayoutKind.Sequential)]
    internal struct Image
    {
        internal byte* Name;
        internal byte* Uri;
        internal byte* MimeType;
        internal ImageUsage Usage;
        internal uint EncodedSize;
        internal byte* Encoded;
        internal uint Width;
        internal uint Height;
        internal byte* Pixels;
        internal TextureFormat Format;
        internal uint MipCount;
        internal MipTable MipOffsets;
        internal MipTable MipSizes;
        internal ulong DataSize;
        internal byte* Data;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Skin
    {
        internal byte* Name;
        internal uint JointCount;
        internal uint* Joints;
        internal Matrix4x4* InverseBinds;
        internal int* BoneParents;
        internal BoneRest* BoneRests;
        internal int Skeleton;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Channel
    {
        internal uint Node;
        internal AnimationPath Path;
        internal Interpolation Interpolation;
        internal uint Morph;
        internal uint KeyCount;
        internal uint Width;
        internal float* Times;
        internal float* Values;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Animation
    {
        internal byte* Name;
        internal float Duration;
        internal uint ChannelCount;
        internal Channel* Channels;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Camera
    {
        internal byte* Name;
        internal uint Orthographic;
        internal float YFov;
        internal float Aspect;
        internal float YMag;
        internal float ZNear;
        internal float ZFar;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Light
    {
        internal byte* Name;
        internal LightKind Kind;
        internal Vector3 Color;
        internal float Intensity;
        internal float Range;
        internal float InnerCone;
        internal float OuterCone;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Permission
    {
        internal PermissionSaid Said;
        internal uint Value;
        internal byte* Text;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct VrmMeta
    {
        internal byte* Name;
        internal byte* Version;
        internal uint AuthorCount;
        internal byte** Authors;
        internal byte* Copyright;
        internal byte* Contact;
        internal uint ReferenceCount;
        internal byte** References;
        internal byte* ThirdPartyLicenses;
        internal int Thumbnail;
        internal byte* LicenseUrl;
        internal byte* LicenseName;
        internal byte* OtherLicenseUrl;
        internal byte* OtherPermissionUrl;
        internal Permission AvatarPermission;
        internal Permission AllowExcessivelyViolentUsage;
        internal Permission AllowExcessivelySexualUsage;
        internal Permission CommercialUsage;
        internal Permission AllowPoliticalOrReligiousUsage;
        internal Permission AllowAntisocialOrHateUsage;
        internal Permission CreditNotation;
        internal Permission AllowRedistribution;
        internal Permission Modification;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Expression
    {
        internal byte* Name;
        internal int Preset;
        internal uint Binary;
        internal AvatarOverride OverrideBlink;
        internal AvatarOverride OverrideLookAt;
        internal AvatarOverride OverrideMouth;
        internal uint MorphCount;
        internal uint ColorCount;
        internal uint TextureCount;
        internal ExpressionMorph* Morphs;
        internal void* Colors;
        internal void* Textures;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Spring
    {
        internal byte* Name;
        internal uint JointCount;
        internal uint GroupCount;
        internal int Center;
        internal AvatarSpringJoint* Joints;
        internal uint* ColliderGroups;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ColliderGroup
    {
        internal byte* Name;
        internal uint ColliderCount;
        internal uint* Colliders;
    }

    [InlineArray(HumanBoneCount)]
    internal struct HumanBoneTable
    {
        private int _first;
    }

    internal const int HumanBoneCount = 55;

    [StructLayout(LayoutKind.Sequential)]
    internal struct Avatar
    {
        internal uint Version;
        internal byte* SpecVersion;
        internal byte* Exporter;
        internal Vector3 Front;
        internal VrmMeta Meta;
        internal HumanBoneTable HumanBones;
        internal uint ExpressionCount;
        internal Expression* Expressions;
        internal AvatarLook LookAt;
        internal uint AnnotationCount;
        internal AvatarMeshView* FirstPerson;
        internal uint SpringCount;
        internal Spring* Springs;
        internal uint ColliderCount;
        internal AvatarCollider* Colliders;
        internal uint ColliderGroupCount;
        internal ColliderGroup* ColliderGroups;
        internal uint ConstraintCount;
        internal AvatarConstraint* Constraints;
        internal HeadShape Head;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ExpressionNode
    {
        internal byte* Name;
        internal uint Node;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Motion
    {
        internal byte* SpecVersion;
        internal HumanBoneTable HumanBones;
        internal uint ExpressionCount;
        internal ExpressionNode* Expressions;
        internal int LookAt;
        internal Vector3 OffsetFromHead;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct MeshInput
    {
        internal uint VertexCount;
        internal uint IndexCount;
        internal uint SurfaceCount;
        internal uint Reserved;
        internal Vector3* Positions;
        internal Vector3* Normals;
        internal Vector2* Uv0;
        internal uint* Indices;
        internal MeshSurface* Surfaces;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Scene
    {
        internal uint AbiVersion;
        internal ModelSource Source;
        internal float UnitInMetres;
        internal uint AxesConverted;
        internal uint NodeCount;
        internal uint RootCount;
        internal uint MeshCount;
        internal uint MaterialCount;
        internal uint ImageCount;
        internal uint SkinCount;
        internal uint AnimationCount;
        internal uint CameraCount;
        internal uint LightCount;
        internal uint NoteCount;
        internal Node* Nodes;
        internal uint* Roots;
        internal Mesh* Meshes;
        internal Material* Materials;
        internal Image* Images;
        internal Skin* Skins;
        internal Animation* Animations;
        internal Camera* Cameras;
        internal Light* Lights;
        internal Avatar* Avatar;
        internal Motion* Motion;
        internal byte** Notes;
        internal byte* Extras;
    }

    [LibraryImport(Library, EntryPoint = "fx_import_default_options")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial Options DefaultOptions();

    [LibraryImport(Library, EntryPoint = "fx_import_abi_version")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint AbiVersion();

    [LibraryImport(Library, EntryPoint = "fx_import_detect")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Detect(byte* bytes, nuint size);

    [LibraryImport(Library, EntryPoint = "fx_import_read")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ImportStatus Read(byte* bytes, nuint size, Options* options, Scene** scene);

    [LibraryImport(Library, EntryPoint = "fx_import_mesh_scene")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ImportStatus MeshScene(MeshInput* input, uint flags, Scene** scene);

    [LibraryImport(Library, EntryPoint = "fx_import_process_mesh")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ImportStatus ProcessMesh(Scene* scene, uint index, uint flags);

    [LibraryImport(Library, EntryPoint = "fx_import_process_image")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ImportStatus ProcessImage(Scene* scene, uint index, uint flags, uint maxSize);

    [LibraryImport(Library, EntryPoint = "fx_import_release_image")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void ReleaseImage(Scene* scene, uint index);

    [LibraryImport(Library, EntryPoint = "fx_import_finish_toon")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void FinishToon(Scene* scene);

    [LibraryImport(Library, EntryPoint = "fx_import_clips")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ImportStatus Clips(Scene* scene, uint flags, int* humanBones, byte** json, nuint* length);

    [LibraryImport(Library, EntryPoint = "fx_import_free")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Free(Scene* scene);

    [LibraryImport(Library, EntryPoint = "fx_import_compressed_size")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong CompressedSize(TextureFormat format, uint width, uint height);

    [LibraryImport(Library, EntryPoint = "fx_import_compress")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ImportStatus Compress(TextureFormat format, void* pixels, uint width, uint height, byte* output);

    [LibraryImport(Library, EntryPoint = "fx_import_decompress")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ImportStatus Decompress(TextureFormat format, byte* blocks, uint width, uint height, void* pixels);

    [LibraryImport(Library, EntryPoint = "fx_import_human_bone_name")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte* HumanBoneName(uint bone);

    [LibraryImport(Library, EntryPoint = "fx_import_preset_name")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte* PresetName(uint preset);

    /// <summary>A C string the scene keeps, as a .NET one; "" for none.</summary>
    internal static string Text(byte* text) => text == null ? "" : Marshal.PtrToStringUTF8((nint)text) ?? "";

    internal static string? TextOrNull(byte* text) => text == null ? null : Marshal.PtrToStringUTF8((nint)text);

    internal static void Check(ImportStatus status)
    {
        if (status != ImportStatus.Ok) throw new ImportException(status);
    }
}
