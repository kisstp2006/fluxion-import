// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.InteropServices;

namespace Fluxion.Import;

/// <summary>What the C core said; the numbers are its <c>fx_import_status</c>.</summary>
public enum ImportStatus
{
    Ok = 0,
    /// <summary>A broken container, a document that does not read, a number past what it names.</summary>
    BadModel = 1,
    /// <summary>glTF of another version, an extension it needs that is not read, FBX before 7.</summary>
    UnsupportedModel = 2,
    OutOfMemory = 3,
    InvalidArgument = 4,
    /// <summary>Neither glTF nor FBX.</summary>
    UnknownFormat = 5,
}

/// <summary>A model the C core refused, or work on it that failed.</summary>
public sealed class ImportException(ImportStatus status) : Exception($"fluxion-import: {status}")
{
    public ImportStatus Status { get; } = status;
}

public enum ModelSource : uint
{
    /// <summary>A <c>.gltf</c>'s JSON.</summary>
    Gltf,
    /// <summary><c>.glb</c>, <c>.vrm</c>, <c>.vrma</c>.</summary>
    Glb,
    FbxBinary,
    FbxAscii,
    /// <summary>A mesh made in code, by <see cref="ImportedModel.FromMesh"/>.</summary>
    Mesh,
}

/// <summary>What is made at import: <see cref="ImportOptions.Flags"/>, and the work
/// <see cref="ImportedModel.ProcessMesh"/> and <see cref="ImportedModel.ProcessImage"/> are asked for.</summary>
[Flags]
public enum ImportFlags : uint
{
    None = 0,
    /// <summary>Every mesh cut into meshlets.</summary>
    Meshlets = 1u << 0,
    /// <summary>And their hierarchy of coarser levels.</summary>
    ClusterLod = 1u << 1,
    /// <summary>Outline normals, face and hair, the head's ellipsoid.</summary>
    Toon = 1u << 2,
    DecodeImages = 1u << 3,
    /// <summary>To BC with their mips.</summary>
    CompressImages = 1u << 4,
    /// <summary>A picture beside the file read through <see cref="ImportOptions.Fetch"/>; else only its uri is kept.</summary>
    FetchImages = 1u << 5,
    /// <summary>The decoded RGBA kept beside what it was compressed to.</summary>
    KeepImagePixels = 1u << 6,
    /// <summary>The bytes given to <see cref="ImportedModel.Read(byte[], ImportOptions?)"/> are kept pinned until the
    /// model is disposed, and pictures inside the file point into them rather than being copied.</summary>
    BorrowBytes = 1u << 7,
}

/// <summary>How a scene's animations become an <c>.anim</c> library: <see cref="ImportedModel.Clips"/>.</summary>
[Flags]
public enum ClipFlags : uint
{
    None = 0,
    /// <summary>A person's bones keyed in a person's space, to play on any avatar.</summary>
    Humanoid = 1u << 0,
    /// <summary>Every clip goes round and round; without it only those whose name ends in <c>loop</c>.</summary>
    Loop = 1u << 1,
    /// <summary>Keys a straight line through their neighbours would give dropped.</summary>
    Thin = 1u << 2,
}

public enum ToonPart : uint
{
    None,
    /// <summary>The face's skin: smoothed round the head.</summary>
    Face,
    /// <summary>Eyes, brows, lashes, mouth.</summary>
    FaceDetail,
    Hair,
    Body,
}

public enum AlphaMode : uint
{
    Opaque,
    Mask,
    Blend,
}

/// <summary>Which of the Khronos material extensions a material has.</summary>
[Flags]
public enum MaterialExtensions : uint
{
    None = 0,
    Unlit = 1u << 0,
    EmissiveStrength = 1u << 1,
    Ior = 1u << 2,
    Specular = 1u << 3,
    Clearcoat = 1u << 4,
    Sheen = 1u << 5,
    Transmission = 1u << 6,
    Volume = 1u << 7,
    Iridescence = 1u << 8,
    Anisotropy = 1u << 9,
    Dispersion = 1u << 10,
    Mtoon = 1u << 11,
}

public enum OutlineMode : uint
{
    None,
    /// <summary>Width in metres.</summary>
    World,
    /// <summary>Width as a share of the screen's height.</summary>
    Screen,
}

/// <summary>What the materials that show a picture use it for.</summary>
[Flags]
public enum ImageUsage : uint
{
    None = 0,
    /// <summary>sRGB colour: BC7.</summary>
    Color = 1u << 0,
    /// <summary>Linear numbers: BC7.</summary>
    Data = 1u << 1,
    /// <summary>A normal map: BC5.</summary>
    Normal = 1u << 2,
    /// <summary>Light past one: BC6H.</summary>
    Hdr = 1u << 3,
}

public enum TextureFormat : uint
{
    None,
    Rgba8,
    Rgba8Srgb,
    Bc7,
    Bc7Srgb,
    /// <summary>Red and green: a normal map's x and y.</summary>
    Bc5,
    /// <summary>Unsigned half floats.</summary>
    Bc6h,
    Rgba32f,
    /// <summary>Only as a DDS picture stores them, 8 bytes a block.</summary>
    Bc1,
    Bc1Srgb,
    /// <summary>Only as a DDS picture stores them.</summary>
    Bc3,
    Bc3Srgb,
    /// <summary>Red alone, only as a DDS picture stores it, 8 bytes a block.</summary>
    Bc4,
}

/// <summary>How a texture is sampled.</summary>
[Flags]
public enum SamplerFlags : uint
{
    None = 0,
    MagNearest = 1u << 0,
    MinNearest = 1u << 1,
    NoMips = 1u << 2,
    ClampU = 1u << 3,
    ClampV = 1u << 4,
    MirrorU = 1u << 5,
    MirrorV = 1u << 6,
}

public enum AnimationPath : uint
{
    Translation,
    Rotation,
    Scale,
    Weights,
}

public enum Interpolation : uint
{
    Linear,
    Step,
    Cubic,
}

public enum LightKind : uint
{
    Directional,
    Point,
    Spot,
}

/// <summary>A texture a material shows, and how.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct TextureRef
{
    /// <summary>Into <see cref="ImportedModel.Images"/>, or -1 for none.</summary>
    public int Image;
    public uint UvSet;
    public Vector2 Offset;
    public Vector2 Scale;
    /// <summary>Radians.</summary>
    public float Rotation;
    public SamplerFlags Sampler;

    public readonly bool IsNone => Image < 0;
}

/// <summary>A run of a mesh's triangles drawn with one material.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct MeshSurface
{
    public uint FirstIndex;
    public uint IndexCount;
    /// <summary>Into <see cref="ImportedModel.Materials"/>, or -1 for none.</summary>
    public int Material;
    /// <summary>Once toon data is made.</summary>
    public ToonPart ToonPart;
}

/// <summary>A vertex a morph moves, and by how much.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct MorphDelta
{
    public uint Vertex;
    public Vector3 Position;
    public Vector3 Normal;
}

/// <summary>At most <see cref="ImportedModel.MeshletVertices"/> vertices and <see cref="ImportedModel.MeshletTriangles"/>
/// triangles of one surface, with its bounds, its cone and where it stands among the levels.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct Meshlet
{
    /// <summary>A level-0 meshlet's <see cref="Source"/>.</summary>
    public const uint NoGroup = uint.MaxValue;

    /// <summary>Into <see cref="ModelMesh.MeshletVertices"/>.</summary>
    public uint VertexOffset;
    /// <summary>Into <see cref="ModelMesh.MeshletTriangles"/>, in bytes: three a triangle.</summary>
    public uint TriangleOffset;
    public uint VertexCount;
    public uint TriangleCount;
    public uint Surface;
    public uint Level;
    /// <summary>Into <see cref="ModelMesh.MeshletGroups"/>: the group it is in, whose error and sphere are its
    /// <see cref="ParentError"/>, <see cref="ParentCenter"/> and <see cref="ParentRadius"/>.</summary>
    public uint Group;
    /// <summary>The group it was simplified from, whose error and sphere are its <see cref="LodError"/>,
    /// <see cref="LodCenter"/> and <see cref="LodRadius"/>; <see cref="NoGroup"/> for a level-0 meshlet.</summary>
    public uint Source;
    /// <summary>Its own triangles' bounding sphere.</summary>
    public Vector3 Center;
    public float Radius;
    public Vector3 ConeAxis;
    public float ConeCutoff;
    public Vector3 ConeApex;
    public float LodError;
    public Vector3 LodCenter;
    public float LodRadius;
    public Vector3 ParentCenter;
    public float ParentRadius;
    public float ParentError;
    private readonly Vector3 _padding;
}

/// <summary>Meshlets simplified together into the next level: its <see cref="Level"/> is the round they were simplified
/// in, at or above each of theirs, as a group that would not simplify enough has its meshlets grouped again with others
/// later.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct MeshletGroup
{
    public uint FirstMeshlet;
    public uint MeshletCount;
    public uint Level;
    public float Error;
    public Vector3 Center;
    public float Radius;
}

/// <summary>The metallic-roughness model and the Khronos extensions' values: which of these the material has is
/// <see cref="Extensions"/>.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct PbrMaterial
{
    public MaterialExtensions Extensions;
    public AlphaMode AlphaMode;
    public float AlphaCutoff;
    public uint DoubleSided;
    public Vector4 BaseColor;
    public TextureRef BaseColorTexture;
    public float Metallic;
    public float Roughness;
    public TextureRef MetallicRoughnessTexture;
    public float NormalScale;
    public TextureRef NormalTexture;
    public float OcclusionStrength;
    public TextureRef OcclusionTexture;
    public Vector3 Emissive;
    public float EmissiveStrength;
    public TextureRef EmissiveTexture;
    public float Ior;
    public float Specular;
    public Vector3 SpecularColor;
    public TextureRef SpecularTexture;
    public TextureRef SpecularColorTexture;
    public float Clearcoat;
    public float ClearcoatRoughness;
    public TextureRef ClearcoatTexture;
    public TextureRef ClearcoatRoughnessTexture;
    public TextureRef ClearcoatNormalTexture;
    public Vector3 SheenColor;
    public float SheenRoughness;
    public TextureRef SheenColorTexture;
    public TextureRef SheenRoughnessTexture;
    public float Transmission;
    public TextureRef TransmissionTexture;
    public float Thickness;
    /// <summary>0 for none: forever.</summary>
    public float AttenuationDistance;
    public Vector3 AttenuationColor;
    public TextureRef ThicknessTexture;
    public float Iridescence;
    public float IridescenceIor;
    public float IridescenceThicknessMin;
    /// <summary>Nanometres.</summary>
    public float IridescenceThicknessMax;
    public TextureRef IridescenceTexture;
    public TextureRef IridescenceThicknessTexture;
    public float Anisotropy;
    public float AnisotropyRotation;
    public TextureRef AnisotropyTexture;
    public float Dispersion;
}

/// <summary>An avatar's own toon material, as VRM 1.0's MToon has it; a 0.x's is read into the same.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct MtoonMaterial
{
    /// <summary>0 for a 0.x's, 1 for a 1.0's.</summary>
    public uint Version;
    public AlphaMode AlphaMode;
    public float AlphaCutoff;
    public uint DoubleSided;
    public Vector4 BaseColor;
    public TextureRef BaseColorTexture;
    public Vector3 Emissive;
    public TextureRef EmissiveTexture;
    public float NormalScale;
    public TextureRef NormalTexture;
    public Vector3 ShadeColor;
    public TextureRef ShadeMultiplyTexture;
    public float ShadingShift;
    public float ShadingShiftTextureScale;
    public TextureRef ShadingShiftTexture;
    public float ShadingToony;
    public float GiEqualization;
    public Vector3 MatcapColor;
    public TextureRef MatcapTexture;
    public Vector3 RimColor;
    public float RimFresnelPower;
    public float RimLift;
    public float RimLightingMix;
    public TextureRef RimMultiplyTexture;
    public OutlineMode OutlineMode;
    public float OutlineWidth;
    public TextureRef OutlineWidthTexture;
    public Vector3 OutlineColor;
    public float OutlineLightingMix;
    public TextureRef UvAnimationMaskTexture;
    public Vector2 UvScroll;
    public float UvRotation;
    public uint TransparentWithZWrite;
    /// <summary>-9 to 9.</summary>
    public int RenderQueueOffset;
    /// <summary>A 0.x's own: 1 for a 1.0's.</summary>
    public float ReceiveShadowRate;
    public float LightColorAttenuation;
}

/// <summary>A bone at rest, under its parent bone.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct BoneRest
{
    public Vector3 Translation;
    public Quaternion Rotation;
    public Vector3 Scale;
}

/// <summary>The head's ellipsoid, in the head bone's space, once toon data is made.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct HeadShape
{
    public uint Found;
    public Vector3 Center;
    public Quaternion Rotation;
    public Vector3 Radii;
}

/// <summary>What a VRM says of one thing it may allow.</summary>
public enum PermissionSaid : uint
{
    /// <summary>One of the values its VRM version has, or that version's own where the file is silent.</summary>
    Known,
    /// <summary>Something its VRM version has not: it allows nothing.</summary>
    Unknown,
    /// <summary>Nothing: VRM 0.x has no such permission.</summary>
    Nothing,
}

/// <summary>Who may wear an avatar.</summary>
public enum AvatarUsers : uint { OnlyAuthor, OnlySeparatelyLicensed, Everyone }

/// <summary>What an avatar may be used for, each what those before it are and more.</summary>
public enum AvatarCommerce : uint { PersonalNonProfit, PersonalProfit, Corporation }

/// <summary>Whether an avatar may be changed, and the changed one given on.</summary>
public enum AvatarModification : uint { Prohibited, Allowed, AllowedAndRedistributed }

/// <summary>What an expression does to the blink, the look or the mouth while it is drawn.</summary>
public enum AvatarOverride : uint { None, Block, Blend }

/// <summary>Who sees a mesh of an avatar: found by the bones it hangs from, all, all but its own eyes, or only those.</summary>
public enum AvatarMeshKind : uint { Auto, Both, ThirdPersonOnly, FirstPersonOnly }

public enum AvatarConstraintKind : uint { Roll, Aim, Rotation }

public enum AvatarAxis : uint { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ }

/// <summary>How far eyes go for what is so many degrees off: up to <see cref="InputMax"/>, as far as
/// <see cref="OutputScale"/>.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct AvatarRange
{
    public float InputMax;
    public float OutputScale;
}

/// <summary>How an avatar looks at things.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct AvatarLook
{
    private readonly uint _byExpression;
    /// <summary>Its eyes from its head bone, in the model's space at rest.</summary>
    public Vector3 Offset;
    public AvatarRange HorizontalInner;
    public AvatarRange HorizontalOuter;
    public AvatarRange VerticalDown;
    public AvatarRange VerticalUp;

    /// <summary>Whether it makes its look expressions, rather than turn its eye bones.</summary>
    public readonly bool ByExpression => _byExpression != 0;
}

/// <summary>Who sees the mesh of a node.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct AvatarMeshView
{
    public uint Node;
    public AvatarMeshKind Kind;
}

/// <summary>A node that swings, and how.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct AvatarSpringJoint
{
    public uint Node;
    /// <summary>The node it swings to, or <see cref="ImportedModel.None"/> for a point 7 cm past it, along the way from
    /// its parent.</summary>
    public int Tail;
    public float HitRadius;
    public float Stiffness;
    public float GravityPower;
    public Vector3 GravityDirection;
    public float Drag;
}

/// <summary>What keeps springs out: a ball at <see cref="Offset"/> from its node, or a capsule from there to
/// <see cref="Tail"/>.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct AvatarCollider
{
    public uint Node;
    private readonly uint _capsule;
    public Vector3 Offset;
    public float Radius;
    public Vector3 Tail;

    public readonly bool IsCapsule => _capsule != 0;
}

/// <summary>A node turned by another.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct AvatarConstraint
{
    public uint Node;
    public AvatarConstraintKind Kind;
    public uint Source;
    /// <summary>What a roll is about: X, Y or Z; what an aim points: any.</summary>
    public AvatarAxis Axis;
    public float Weight;
}

/// <summary>A morph an expression draws, and how far.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct ExpressionMorph
{
    public uint Node;
    public uint Morph;
    public float Weight;
}
