# SPDX-License-Identifier: MIT OR Apache-2.0
"""The FBX test set: four scenes made in Blender, each written as an FBX and
as a glTF binary, which the C tests read and set beside each other.

    blender --background --factory-startup --python Tools/make_fbx_set.py -- Data/UnitTests/Import/Fbx

static   boxes and a cylinder, turned, stretched and one under another, with materials
skinned  a cylinder bent by three bones
morphs   a sphere with two shape keys
animated the skinned one with two actions, which turn its bones and move it

Then Tools/fbx_to_ascii.py writes each FBX again as ASCII."""

import math
import os
import sys

import bmesh
import bpy
from mathutils import Quaternion

FRAMES_PER_SECOND = 24
LAST_FRAME = 25
BONE_LENGTH = 1.0
BONE_NAMES = ("Root", "Mid", "Tip")


def start_empty():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.fps = FRAMES_PER_SECOND
    scene.frame_start = 1
    scene.frame_end = LAST_FRAME


def material(name, color):
    made = bpy.data.materials.new(name)
    principled = made.node_tree.nodes.get("Principled BSDF") if made.node_tree else None
    if principled is not None:
        principled.inputs["Base Color"].default_value = (*color, 1.0)
        principled.inputs["Roughness"].default_value = 0.6
        principled.inputs["Metallic"].default_value = 0.0
    made.diffuse_color = (*color, 1.0)
    return made


def named(object_, name):
    object_.name = name
    object_.data.name = name
    return object_


def static_scene():
    start_empty()
    bpy.ops.mesh.primitive_cube_add(size=1.0, location=(1.0, 0.0, 0.5), rotation=(0.0, 0.0, math.radians(30.0)), scale=(1.0, 2.0, 1.0))
    crate = named(bpy.context.object, "Crate")
    crate.data.materials.append(material("Red", (0.8, 0.1, 0.1)))
    bpy.ops.mesh.primitive_cylinder_add(vertices=16, radius=0.2, depth=1.0, location=(1.0, 0.0, 1.5))
    pipe = named(bpy.context.object, "Pipe")
    pipe.data.materials.append(material("Blue", (0.1, 0.2, 0.8)))
    pipe.parent = crate
    pipe.matrix_parent_inverse = crate.matrix_world.inverted()
    bpy.ops.mesh.primitive_plane_add(size=4.0, location=(0.0, 0.0, 0.0))
    floor = named(bpy.context.object, "Floor")
    floor.data.materials.append(material("Grey", (0.5, 0.5, 0.5)))


def rig_with_arm():
    """Three bones up the z axis, and a cylinder round them weighted to each by height."""
    bpy.ops.object.armature_add(enter_editmode=True, location=(0.0, 0.0, 0.0))
    rig = named(bpy.context.object, "Rig")
    bones = rig.data.edit_bones
    parent = None
    for index, name in enumerate(BONE_NAMES):
        bone = bones[0] if index == 0 else bones.new(name)
        bone.name = name
        bone.head = (0.0, 0.0, index * BONE_LENGTH)
        bone.tail = (0.0, 0.0, (index + 1) * BONE_LENGTH)
        if parent is not None:
            bone.parent = parent
            bone.use_connect = True
        parent = bone
    bpy.ops.object.mode_set(mode="OBJECT")

    height = BONE_LENGTH * len(BONE_NAMES)
    bpy.ops.mesh.primitive_cylinder_add(vertices=12, radius=0.25, depth=height, location=(0.0, 0.0, height / 2))
    arm = named(bpy.context.object, "Arm")
    built = bmesh.new()
    built.from_mesh(arm.data)
    upright = [edge for edge in built.edges if abs(edge.verts[0].co.z - edge.verts[1].co.z) > 0.5]
    bmesh.ops.subdivide_edges(built, edges=upright, cuts=5, use_grid_fill=True)
    built.to_mesh(arm.data)
    built.free()
    arm.data.materials.append(material("Skin", (0.9, 0.7, 0.6)))

    groups = [arm.vertex_groups.new(name=name) for name in BONE_NAMES]
    for vertex in arm.data.vertices:
        up = vertex.co.z + height / 2
        shares = [max(0.0, 1.0 - abs(up - (index + 0.5) * BONE_LENGTH) / BONE_LENGTH) for index in range(len(BONE_NAMES))]
        total = sum(shares) or 1.0
        for group, share in zip(groups, shares):
            if share > 0.0:
                group.add([vertex.index], share / total, "REPLACE")
    arm.parent = rig
    modifier = arm.modifiers.new("Armature", "ARMATURE")
    modifier.object = rig
    return rig


def skinned_scene():
    start_empty()
    rig_with_arm()


def morphs_scene():
    start_empty()
    bpy.ops.mesh.primitive_uv_sphere_add(segments=16, ring_count=8, radius=0.5, location=(0.0, 0.0, 1.0))
    head = named(bpy.context.object, "Head")
    head.data.materials.append(material("Face", (0.95, 0.8, 0.7)))
    head.shape_key_add(name="Basis")
    smile = head.shape_key_add(name="Smile")
    for index, vertex in enumerate(head.data.vertices):
        if vertex.co.z < -0.1 and vertex.co.y < 0.0:
            smile.data[index].co.z += 0.1
    blink = head.shape_key_add(name="Blink")
    for index, vertex in enumerate(head.data.vertices):
        if vertex.co.z > 0.1 and vertex.co.y < 0.0:
            blink.data[index].co.z -= 0.08


def keyed_action(rig, name, bone_name, axis, moves):
    """An action turning one bone out and back, and, where it moves, the rig along y."""
    action = bpy.data.actions.new(name)
    rig.animation_data.action = action
    bone = rig.pose.bones[bone_name]
    bone.rotation_mode = "QUATERNION"
    for frame, degrees in ((1, 0.0), (13, 50.0), (LAST_FRAME, 0.0)):
        bone.rotation_quaternion = Quaternion(axis, math.radians(degrees))
        bone.keyframe_insert("rotation_quaternion", frame=frame)
        if moves:
            rig.location = (0.0, 0.04 * (frame - 1), 0.0)
            rig.keyframe_insert("location", frame=frame)
    rig.location = (0.0, 0.0, 0.0)
    for other in rig.pose.bones:
        other.rotation_quaternion = Quaternion()
    action.use_fake_user = True
    rig.animation_data.action = None
    return action


def into_tracks(rig, actions):
    """Each action a track of its own: what the glTF writer reads them from.
    The FBX writer bakes every track into every stack, so it is written first."""
    for action in actions:
        track = rig.animation_data.nla_tracks.new()
        track.name = action.name
        track.strips.new(action.name, 1, action)


def animated_scene():
    start_empty()
    rig = rig_with_arm()
    rig.animation_data_create()
    return rig, [keyed_action(rig, "Wave", "Mid", (1.0, 0.0, 0.0), True), keyed_action(rig, "Bend", "Tip", (0.0, 1.0, 0.0), False)]


def write(folder, name, made):
    animated = made is not None
    bpy.ops.export_scene.fbx(
        filepath=os.path.join(folder, name + ".fbx"),
        add_leaf_bones=False,
        bake_anim=animated,
        bake_anim_use_all_actions=animated,
        bake_anim_use_nla_strips=False,
        bake_anim_force_startend_keying=True,
        bake_anim_simplify_factor=0.0,
    )
    if animated:
        into_tracks(*made)
    # A clip starts at its first key, as an FBX's stack is read.
    bpy.ops.export_scene.gltf(
        filepath=os.path.join(folder, name + ".glb"),
        export_format="GLB",
        export_animations=animated,
        export_animation_mode="ACTIONS",
        export_anim_slide_to_zero=True,
        export_force_sampling=True,
    )


def main():
    folder = os.path.abspath(sys.argv[sys.argv.index("--") + 1])
    os.makedirs(folder, exist_ok=True)
    for name, make in (("static", static_scene), ("skinned", skinned_scene), ("morphs", morphs_scene), ("animated", animated_scene)):
        write(folder, name, make())


main()
