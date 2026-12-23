// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Collections;

namespace Fluxion.Import;

/// <summary>A part of an <see cref="ImportedModel"/> that a <see cref="PartList{TPart}"/> hands out by index.</summary>
public unsafe interface IModelPart<TPart> where TPart : struct, IModelPart<TPart>
{
    /// <summary>The part at <paramref name="index"/> of the C core's array starting at <paramref name="items"/>.</summary>
    static abstract TPart At(void* items, int index);
}

/// <summary>A model's nodes, meshes or other parts, by index, without copying them out.</summary>
public readonly unsafe struct PartList<TPart> : IReadOnlyList<TPart> where TPart : struct, IModelPart<TPart>
{
    private readonly void* _items;

    internal PartList(void* items, int count)
    {
        _items = items;
        Count = items == null ? 0 : count;
    }

    public int Count { get; }

    public TPart this[int index] => (uint)index < (uint)Count ? TPart.At(_items, index) : throw new ArgumentOutOfRangeException(nameof(index));

    public Enumerator GetEnumerator() => new(this);

    IEnumerator<TPart> IEnumerable<TPart>.GetEnumerator() => GetEnumerator();

    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

    public struct Enumerator(PartList<TPart> list) : IEnumerator<TPart>
    {
        private int _index = -1;

        public readonly TPart Current => list[_index];

        readonly object IEnumerator.Current => Current;

        public bool MoveNext() => ++_index < list.Count;

        public void Reset() => _index = -1;

        public readonly void Dispose()
        {
        }
    }
}

/// <summary>Spans over what the C core keeps: none where it keeps nothing.</summary>
internal static unsafe class Spans
{
    internal static ReadOnlySpan<T> Of<T>(T* items, long count) where T : unmanaged =>
        items == null || count <= 0 ? default : new ReadOnlySpan<T>(items, checked((int)count));
}

/// <summary>A node of the scene's tree: where it is under its parent, and what it carries.</summary>
public readonly unsafe struct ModelNode : IModelPart<ModelNode>
{
    private readonly Native.Node* _node;

    internal ModelNode(Native.Node* node) => _node = node;

    static ModelNode IModelPart<ModelNode>.At(void* items, int index) => new((Native.Node*)items + index);

    public string Name => Native.Text(_node->Name);
    /// <summary>Its parent node, or <see cref="ImportedModel.None"/> for a root.</summary>
    public int Parent => _node->Parent;
    public ReadOnlySpan<uint> Children => Spans.Of(_node->Children, _node->ChildCount);
    public Vector3 Translation => _node->Translation;
    public Quaternion Rotation => _node->Rotation;
    public Vector3 Scale => _node->Scale;
    /// <summary>Its place under its parent, as System.Numerics multiplies: scale, then turn, then move.</summary>
    public Matrix4x4 LocalMatrix =>
        Matrix4x4.CreateScale(Scale) * Matrix4x4.CreateFromQuaternion(Rotation) * Matrix4x4.CreateTranslation(Translation);
    /// <summary>Into <see cref="ImportedModel.Meshes"/>, or <see cref="ImportedModel.None"/>; so are the next three.</summary>
    public int Mesh => _node->Mesh;
    public int Skin => _node->Skin;
    public int Camera => _node->Camera;
    public int Light => _node->Light;
    /// <summary>Its mesh's morphs' weights, where it gives its own.</summary>
    public ReadOnlySpan<float> Weights => Spans.Of(_node->Weights, _node->WeightCount);
    /// <summary>Its extras and extensions as JSON text, or null.</summary>
    public string? Extras => Native.TextOrNull(_node->Extras);
}

/// <summary>A mesh: its vertices in streams, its triangles in surfaces of one material each, its morphs, and what
/// was made at import - meshlets with their levels, outline and face normals.</summary>
public readonly unsafe struct ModelMesh : IModelPart<ModelMesh>
{
    private readonly Native.Mesh* _mesh;

    internal ModelMesh(Native.Mesh* mesh) => _mesh = mesh;

    static ModelMesh IModelPart<ModelMesh>.At(void* items, int index) => new((Native.Mesh*)items + index);

    public string Name => Native.Text(_mesh->Name);
    public int VertexCount => (int)_mesh->VertexCount;
    public ReadOnlySpan<Vector3> Positions => Spans.Of(_mesh->Positions, _mesh->VertexCount);
    public ReadOnlySpan<Vector3> Normals => Spans.Of(_mesh->Normals, _mesh->VertexCount);
    /// <summary>W is 1 or -1: how the bitangent turns.</summary>
    public ReadOnlySpan<Vector4> Tangents => Spans.Of(_mesh->Tangents, _mesh->VertexCount);
    public ReadOnlySpan<Vector2> Uv0 => Spans.Of(_mesh->Uv0, _mesh->VertexCount);
    /// <summary>Empty where it has no second set.</summary>
    public ReadOnlySpan<Vector2> Uv1 => Spans.Of(_mesh->Uv1, _mesh->VertexCount);
    /// <summary>Linear; empty where it has none.</summary>
    public ReadOnlySpan<Vector4> Colors => Spans.Of(_mesh->Colors, _mesh->VertexCount);
    /// <summary>Four a vertex, into its skin's joints; empty for a mesh no skin bends.</summary>
    public ReadOnlySpan<ushort> Joints => Spans.Of(_mesh->Joints, _mesh->VertexCount * 4L);
    /// <summary>Four a vertex, summing to one.</summary>
    public ReadOnlySpan<Vector4> Weights => Spans.Of(_mesh->Weights, _mesh->Joints == null ? 0 : _mesh->VertexCount);
    /// <summary>Three a triangle.</summary>
    public ReadOnlySpan<uint> Indices => Spans.Of(_mesh->Indices, _mesh->IndexCount);
    public ReadOnlySpan<MeshSurface> Surfaces => Spans.Of(_mesh->Surfaces, _mesh->SurfaceCount);
    public PartList<MeshMorph> Morphs => new(_mesh->Morphs, (int)_mesh->MorphCount);
    public Vector3 BoundsMin => _mesh->BoundsMin;
    public Vector3 BoundsMax => _mesh->BoundsMax;

    /// <summary>Every level's meshlets, the finest first.</summary>
    public ReadOnlySpan<Meshlet> Meshlets => Spans.Of(_mesh->Meshlets, _mesh->MeshletCount);
    /// <summary>Indices into the vertex streams, a meshlet's run from its <see cref="Meshlet.VertexOffset"/>.</summary>
    public ReadOnlySpan<uint> MeshletVertices => Spans.Of(_mesh->MeshletVertices, _mesh->MeshletVertexCount);
    /// <summary>Three bytes a triangle, each into its meshlet's own vertices.</summary>
    public ReadOnlySpan<byte> MeshletTriangles => Spans.Of(_mesh->MeshletTriangles, _mesh->MeshletTriangleCount * 3L);
    public ReadOnlySpan<MeshletGroup> MeshletGroups => Spans.Of(_mesh->MeshletGroups, _mesh->MeshletGroupCount);
    /// <summary>1 where only meshlets were made, more with cluster levels.</summary>
    public int LodLevelCount => (int)_mesh->LodLevelCount;

    /// <summary>Smoothed across seams, for inverted-hull outlines; empty unless toon data was made.</summary>
    public ReadOnlySpan<Vector3> OutlineNormals => Spans.Of(_mesh->OutlineNormals, _mesh->VertexCount);
    /// <summary>Round the head's ellipsoid on the face's vertices, the normal elsewhere; empty unless an avatar's.</summary>
    public ReadOnlySpan<Vector3> FaceNormals => Spans.Of(_mesh->FaceNormals, _mesh->VertexCount);
    public string? Extras => Native.TextOrNull(_mesh->Extras);
}

/// <summary>A blend shape: the vertices it moves, each once.</summary>
public readonly unsafe struct MeshMorph : IModelPart<MeshMorph>
{
    private readonly Native.Morph* _morph;

    internal MeshMorph(Native.Morph* morph) => _morph = morph;

    static MeshMorph IModelPart<MeshMorph>.At(void* items, int index) => new((Native.Morph*)items + index);

    public string Name => Native.Text(_morph->Name);
    /// <summary>The weight the file draws it at.</summary>
    public float Weight => _morph->Weight;
    public ReadOnlySpan<MorphDelta> Deltas => Spans.Of(_morph->Deltas, _morph->DeltaCount);
}

/// <summary>A material: the metallic-roughness model with the Khronos extensions, and an avatar's MToon.</summary>
public readonly unsafe struct ModelMaterial : IModelPart<ModelMaterial>
{
    private readonly Native.Material* _material;

    internal ModelMaterial(Native.Material* material) => _material = material;

    static ModelMaterial IModelPart<ModelMaterial>.At(void* items, int index) => new((Native.Material*)items + index);

    public string Name => Native.Text(_material->Name);
    public ref readonly PbrMaterial Pbr => ref _material->Pbr;
    public bool HasMtoon => _material->Mtoon != null;
    /// <summary>An avatar's own material; see <see cref="HasMtoon"/>.</summary>
    public ref readonly MtoonMaterial Mtoon
    {
        get
        {
            if (_material->Mtoon == null) throw new InvalidOperationException("the material has no MToon");
            return ref *_material->Mtoon;
        }
    }
    public string? Extras => Native.TextOrNull(_material->Extras);
}

/// <summary>A picture: as the file stores it, and what import made of it - BC blocks with every mip.</summary>
public readonly unsafe struct ModelImage : IModelPart<ModelImage>
{
    private const int Rgba8Bytes = 4;
    private const int Rgba32fBytes = 16;

    private readonly Native.Image* _image;

    internal ModelImage(Native.Image* image) => _image = image;

    static ModelImage IModelPart<ModelImage>.At(void* items, int index) => new((Native.Image*)items + index);

    public string Name => Native.Text(_image->Name);
    /// <summary>Where it is beside the file, or null for one inside it.</summary>
    public string? Uri => Native.TextOrNull(_image->Uri);
    public string MimeType => Native.Text(_image->MimeType);
    public ImageUsage Usage => _image->Usage;
    /// <summary>As stored - PNG, JPEG, TGA, DDS...; empty for one not read or given back.</summary>
    public ReadOnlySpan<byte> Encoded => Spans.Of(_image->Encoded, _image->EncodedSize);
    /// <summary>Once decoded.</summary>
    public int Width => (int)_image->Width;
    public int Height => (int)_image->Height;
    /// <summary>RGBA8, or RGBA32F for an HDR picture; empty unless kept.</summary>
    public ReadOnlySpan<byte> Pixels =>
        Spans.Of(_image->Pixels, (long)_image->Width * _image->Height * (Usage.HasFlag(ImageUsage.Hdr) ? Rgba32fBytes : Rgba8Bytes));
    public TextureFormat Format => _image->Format;
    public int MipCount => (int)_image->MipCount;
    /// <summary>Every mip, the largest first; a DDS picture's inside <see cref="Encoded"/>.</summary>
    public ReadOnlySpan<byte> Data => Spans.Of(_image->Data, (long)_image->DataSize);

    /// <summary>One level's bytes: 0 is the largest.</summary>
    public ReadOnlySpan<byte> Mip(int level) =>
        (uint)level < _image->MipCount ? Data.Slice((int)_image->MipOffsets[level], (int)_image->MipSizes[level])
                                       : throw new ArgumentOutOfRangeException(nameof(level));
}

/// <summary>A skin: the nodes that are its bones, each bone's inverse bind matrix, parent and place at rest.</summary>
public readonly unsafe struct ModelSkin : IModelPart<ModelSkin>
{
    private readonly Native.Skin* _skin;

    internal ModelSkin(Native.Skin* skin) => _skin = skin;

    static ModelSkin IModelPart<ModelSkin>.At(void* items, int index) => new((Native.Skin*)items + index);

    public string Name => Native.Text(_skin->Name);
    /// <summary>Node indices.</summary>
    public ReadOnlySpan<uint> Joints => Spans.Of(_skin->Joints, _skin->JointCount);
    /// <summary>The file's column-major matrices, which are System.Numerics' row-vector ones as they are.</summary>
    public ReadOnlySpan<Matrix4x4> InverseBinds => Spans.Of(_skin->InverseBinds, _skin->JointCount);
    /// <summary>A joint index each, or <see cref="ImportedModel.None"/>.</summary>
    public ReadOnlySpan<int> BoneParents => Spans.Of(_skin->BoneParents, _skin->JointCount);
    public ReadOnlySpan<BoneRest> BoneRests => Spans.Of(_skin->BoneRests, _skin->JointCount);
    /// <summary>The node its top bones hang from, or <see cref="ImportedModel.None"/>.</summary>
    public int Skeleton => _skin->Skeleton;
}

/// <summary>An animation: a glTF one, or an FBX stack.</summary>
public readonly unsafe struct ModelAnimation : IModelPart<ModelAnimation>
{
    private readonly Native.Animation* _animation;

    internal ModelAnimation(Native.Animation* animation) => _animation = animation;

    static ModelAnimation IModelPart<ModelAnimation>.At(void* items, int index) => new((Native.Animation*)items + index);

    public string Name => Native.Text(_animation->Name);
    /// <summary>Its last key's time, in seconds.</summary>
    public float Duration => _animation->Duration;
    public PartList<AnimationChannel> Channels => new(_animation->Channels, (int)_animation->ChannelCount);
}

/// <summary>One node's translation, rotation, scale or morph weights over time.</summary>
public readonly unsafe struct AnimationChannel : IModelPart<AnimationChannel>
{
    private const int CubicValuesPerKey = 3;

    private readonly Native.Channel* _channel;

    internal AnimationChannel(Native.Channel* channel) => _channel = channel;

    static AnimationChannel IModelPart<AnimationChannel>.At(void* items, int index) => new((Native.Channel*)items + index);

    public int Node => (int)_channel->Node;
    public AnimationPath Path => _channel->Path;
    public Interpolation Interpolation => _channel->Interpolation;
    /// <summary>For weights: which of the node's mesh's morphs.</summary>
    public int Morph => (int)_channel->Morph;
    /// <summary>Numbers a value: 3, 4 or 1.</summary>
    public int Width => (int)_channel->Width;
    /// <summary>Seconds, rising.</summary>
    public ReadOnlySpan<float> Times => Spans.Of(_channel->Times, _channel->KeyCount);
    /// <summary><see cref="Width"/> a key; for a cubic one an in-tangent, the value and an out-tangent.</summary>
    public ReadOnlySpan<float> Values =>
        Spans.Of(_channel->Values, (long)_channel->KeyCount * _channel->Width * (Interpolation == Interpolation.Cubic ? CubicValuesPerKey : 1));
}

public readonly unsafe struct ModelCamera : IModelPart<ModelCamera>
{
    private readonly Native.Camera* _camera;

    internal ModelCamera(Native.Camera* camera) => _camera = camera;

    static ModelCamera IModelPart<ModelCamera>.At(void* items, int index) => new((Native.Camera*)items + index);

    public string Name => Native.Text(_camera->Name);
    public bool Orthographic => _camera->Orthographic != 0;
    /// <summary>Radians.</summary>
    public float YFov => _camera->YFov;
    /// <summary>0 for the screen's.</summary>
    public float Aspect => _camera->Aspect;
    /// <summary>Half the height, for an orthographic one.</summary>
    public float YMag => _camera->YMag;
    public float ZNear => _camera->ZNear;
    /// <summary>0 for none.</summary>
    public float ZFar => _camera->ZFar;
}

public readonly unsafe struct ModelLight : IModelPart<ModelLight>
{
    private readonly Native.Light* _light;

    internal ModelLight(Native.Light* light) => _light = light;

    static ModelLight IModelPart<ModelLight>.At(void* items, int index) => new((Native.Light*)items + index);

    public string Name => Native.Text(_light->Name);
    public LightKind Kind => _light->Kind;
    public Vector3 Color => _light->Color;
    /// <summary>glTF's: lux for a sun, candela otherwise.</summary>
    public float Intensity => _light->Intensity;
    /// <summary>0 for none.</summary>
    public float Range => _light->Range;
    public float InnerCone => _light->InnerCone;
    public float OuterCone => _light->OuterCone;
}

/// <summary>A VRM's avatar: which node is which of a person's bones, its expressions, its head.</summary>
public readonly unsafe struct ModelAvatar
{
    private readonly Native.Avatar* _avatar;

    internal ModelAvatar(Native.Avatar* avatar) => _avatar = avatar;

    /// <summary>0 for 0.x, 1 for 1.0.</summary>
    public int Version => (int)_avatar->Version;
    public string SpecVersion => Native.Text(_avatar->SpecVersion);
    public string Exporter => Native.Text(_avatar->Exporter);
    /// <summary>+Z for 1.0, -Z for 0.x.</summary>
    public Vector3 Front => _avatar->Front;
    public string Name => Native.Text(_avatar->Meta.Name);
    /// <summary>The avatar's own, as its author counts them.</summary>
    public string AvatarVersion => Native.Text(_avatar->Meta.Version);
    public string[] Authors => TextsOf(_avatar->Meta.Authors, _avatar->Meta.AuthorCount);
    public string Copyright => Native.Text(_avatar->Meta.Copyright);
    public string Contact => Native.Text(_avatar->Meta.Contact);
    /// <summary>What it was made after.</summary>
    public string[] References => TextsOf(_avatar->Meta.References, _avatar->Meta.ReferenceCount);
    public string ThirdPartyLicenses => Native.Text(_avatar->Meta.ThirdPartyLicenses);
    /// <summary>Into <see cref="ImportedModel.Images"/>, or <see cref="ImportedModel.None"/>.</summary>
    public int Thumbnail => _avatar->Meta.Thumbnail;
    public string LicenseUrl => Native.Text(_avatar->Meta.LicenseUrl);
    /// <summary>A 0.x's licence by name, or empty.</summary>
    public string LicenseName => Native.Text(_avatar->Meta.LicenseName);
    public string OtherLicenseUrl => Native.Text(_avatar->Meta.OtherLicenseUrl);
    public string OtherPermissionUrl => Native.Text(_avatar->Meta.OtherPermissionUrl);

    public AvatarPermission<AvatarUsers> Users => new(_avatar->Meta.AvatarPermission);
    public AvatarPermission<AvatarCommerce> Commerce => new(_avatar->Meta.CommercialUsage);
    public AvatarPermission<AvatarModification> Modification => new(_avatar->Meta.Modification);
    public AvatarPermission<bool> ViolentUse => new(_avatar->Meta.AllowExcessivelyViolentUsage);
    public AvatarPermission<bool> SexualUse => new(_avatar->Meta.AllowExcessivelySexualUsage);
    public AvatarPermission<bool> PoliticalOrReligiousUse => new(_avatar->Meta.AllowPoliticalOrReligiousUsage);
    public AvatarPermission<bool> AntisocialOrHatefulUse => new(_avatar->Meta.AllowAntisocialOrHateUsage);
    public AvatarPermission<bool> Redistribution => new(_avatar->Meta.AllowRedistribution);
    /// <summary>Whether it may be shown with no word of who made it.</summary>
    public AvatarPermission<bool> UseWithoutCredit => new(_avatar->Meta.CreditNotation);

    /// <summary>A node for each of a person's bones, in <see cref="ImportedModel.HumanBoneName"/>'s order, or
    /// <see cref="ImportedModel.None"/>.</summary>
    public ReadOnlySpan<int> HumanBones => new(&_avatar->HumanBones, Native.HumanBoneCount);
    /// <summary>The presets first, in their order, then its own.</summary>
    public PartList<AvatarExpression> Expressions => new(_avatar->Expressions, (int)_avatar->ExpressionCount);
    public HeadShape Head => _avatar->Head;
    public AvatarLook LookAt => _avatar->LookAt;
    /// <summary>Who sees which node's mesh; those it does not name are <see cref="AvatarMeshKind.Auto"/>.</summary>
    public ReadOnlySpan<AvatarMeshView> FirstPerson => Spans.Of(_avatar->FirstPerson, _avatar->AnnotationCount);
    public PartList<AvatarSpring> Springs => new(_avatar->Springs, (int)_avatar->SpringCount);
    public ReadOnlySpan<AvatarCollider> Colliders => Spans.Of(_avatar->Colliders, _avatar->ColliderCount);
    public PartList<AvatarColliderGroup> ColliderGroups => new(_avatar->ColliderGroups, (int)_avatar->ColliderGroupCount);
    /// <summary>In the order they are to be worked out.</summary>
    public ReadOnlySpan<AvatarConstraint> Constraints => Spans.Of(_avatar->Constraints, _avatar->ConstraintCount);

    private static string[] TextsOf(byte** items, uint count)
    {
        var texts = new string[count];
        for (var at = 0; at < texts.Length; at++) texts[at] = Native.Text(items[at]);
        return texts;
    }
}

/// <summary>What a VRM says of one thing it may allow.</summary>
public readonly unsafe struct AvatarPermission<T> where T : unmanaged
{
    private readonly Native.Permission _permission;

    internal AvatarPermission(Native.Permission permission) => _permission = permission;

    public PermissionSaid Said => _permission.Said;
    /// <summary>What it allows: the least there is for one it has not, null where it says nothing.</summary>
    public T? Value
    {
        get
        {
            if (Said == PermissionSaid.Nothing) return null;
            var value = Said == PermissionSaid.Known ? _permission.Value : 0;
            return *(T*)&value;
        }
    }
    /// <summary>An unknown one as the file spells it, or empty.</summary>
    public string Text => Native.Text(_permission.Text);
}

/// <summary>Joints that swing together, each before those it carries.</summary>
public readonly unsafe struct AvatarSpring : IModelPart<AvatarSpring>
{
    private readonly Native.Spring* _spring;

    internal AvatarSpring(Native.Spring* spring) => _spring = spring;

    static AvatarSpring IModelPart<AvatarSpring>.At(void* items, int index) => new((Native.Spring*)items + index);

    public string Name => Native.Text(_spring->Name);
    /// <summary>The node it swings with, or <see cref="ImportedModel.None"/> for the world.</summary>
    public int Center => _spring->Center;
    public ReadOnlySpan<AvatarSpringJoint> Joints => Spans.Of(_spring->Joints, _spring->JointCount);
    /// <summary>Into <see cref="ModelAvatar.ColliderGroups"/>.</summary>
    public ReadOnlySpan<uint> ColliderGroups => Spans.Of(_spring->ColliderGroups, _spring->GroupCount);
}

public readonly unsafe struct AvatarColliderGroup : IModelPart<AvatarColliderGroup>
{
    private readonly Native.ColliderGroup* _group;

    internal AvatarColliderGroup(Native.ColliderGroup* group) => _group = group;

    static AvatarColliderGroup IModelPart<AvatarColliderGroup>.At(void* items, int index) => new((Native.ColliderGroup*)items + index);

    public string Name => Native.Text(_group->Name);
    /// <summary>Into <see cref="ModelAvatar.Colliders"/>.</summary>
    public ReadOnlySpan<uint> Colliders => Spans.Of(_group->Colliders, _group->ColliderCount);
}

public readonly unsafe struct AvatarExpression : IModelPart<AvatarExpression>
{
    private readonly Native.Expression* _expression;

    internal AvatarExpression(Native.Expression* expression) => _expression = expression;

    static AvatarExpression IModelPart<AvatarExpression>.At(void* items, int index) => new((Native.Expression*)items + index);

    /// <summary>A preset's as 1.0 spells it, <c>blinkLeft</c>, or its own.</summary>
    public string Name => Native.Text(_expression->Name);
    /// <summary>In <see cref="ImportedModel.PresetName"/>'s order, or <see cref="ImportedModel.None"/>.</summary>
    public int Preset => _expression->Preset;
    public bool Binary => _expression->Binary != 0;
    public AvatarOverride OverrideBlink => _expression->OverrideBlink;
    public AvatarOverride OverrideLookAt => _expression->OverrideLookAt;
    public AvatarOverride OverrideMouth => _expression->OverrideMouth;
    public ReadOnlySpan<ExpressionMorph> Morphs => Spans.Of(_expression->Morphs, _expression->MorphCount);
}

/// <summary>A <c>.vrma</c>'s person: which node is which bone, and which node each expression is keyed on.</summary>
public readonly unsafe struct ModelMotion
{
    private readonly Native.Motion* _motion;

    internal ModelMotion(Native.Motion* motion) => _motion = motion;

    public string SpecVersion => Native.Text(_motion->SpecVersion);
    public ReadOnlySpan<int> HumanBones => new(&_motion->HumanBones, Native.HumanBoneCount);
    public int ExpressionCount => (int)_motion->ExpressionCount;
    /// <summary>An expression's name, and the node whose X is its weight.</summary>
    public (string Name, int Node) Expression(int index) =>
        (uint)index < _motion->ExpressionCount
            ? (Native.Text(_motion->Expressions[index].Name), (int)_motion->Expressions[index].Node)
            : throw new ArgumentOutOfRangeException(nameof(index));
    /// <summary>The node whose turn says where the eyes look, or <see cref="ImportedModel.None"/>.</summary>
    public int LookAt => _motion->LookAt;
    public Vector3 OffsetFromHead => _motion->OffsetFromHead;
}
