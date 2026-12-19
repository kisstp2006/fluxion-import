/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* VRM's names for a person's bones and its expressions, and how its bones
 * hang from each other. */

#include "import_internal.h"

const char *const human_bone_names[FX_HUMAN_BONE_COUNT] = {
    "hips", "spine", "chest", "upperChest", "neck", "head",
    "leftEye", "rightEye", "jaw",
    "leftUpperLeg", "leftLowerLeg", "leftFoot", "leftToes",
    "rightUpperLeg", "rightLowerLeg", "rightFoot", "rightToes",
    "leftShoulder", "leftUpperArm", "leftLowerArm", "leftHand",
    "rightShoulder", "rightUpperArm", "rightLowerArm", "rightHand",
    "leftThumbMetacarpal", "leftThumbProximal", "leftThumbDistal",
    "leftIndexProximal", "leftIndexIntermediate", "leftIndexDistal",
    "leftMiddleProximal", "leftMiddleIntermediate", "leftMiddleDistal",
    "leftRingProximal", "leftRingIntermediate", "leftRingDistal",
    "leftLittleProximal", "leftLittleIntermediate", "leftLittleDistal",
    "rightThumbMetacarpal", "rightThumbProximal", "rightThumbDistal",
    "rightIndexProximal", "rightIndexIntermediate", "rightIndexDistal",
    "rightMiddleProximal", "rightMiddleIntermediate", "rightMiddleDistal",
    "rightRingProximal", "rightRingIntermediate", "rightRingDistal",
    "rightLittleProximal", "rightLittleIntermediate", "rightLittleDistal",
};

const char *const preset_names[FX_PRESET_COUNT] = {
    "happy", "angry", "sad", "relaxed", "surprised",
    "aa", "ih", "ou", "ee", "oh",
    "blink", "blinkLeft", "blinkRight",
    "lookUp", "lookDown", "lookLeft", "lookRight",
    "neutral",
};

/* Each bone's parent as VRM lays a person out, FX_IMPORT_NONE for the hips. */
static const int8_t human_bone_parents[FX_HUMAN_BONE_COUNT] = {
    [FX_HUMAN_HIPS] = FX_IMPORT_NONE,
    [FX_HUMAN_SPINE] = FX_HUMAN_HIPS, [FX_HUMAN_LEFT_UPPER_LEG] = FX_HUMAN_HIPS, [FX_HUMAN_RIGHT_UPPER_LEG] = FX_HUMAN_HIPS,
    [FX_HUMAN_CHEST] = FX_HUMAN_SPINE,
    [FX_HUMAN_UPPER_CHEST] = FX_HUMAN_CHEST,
    [FX_HUMAN_NECK] = FX_HUMAN_UPPER_CHEST, [FX_HUMAN_LEFT_SHOULDER] = FX_HUMAN_UPPER_CHEST, [FX_HUMAN_RIGHT_SHOULDER] = FX_HUMAN_UPPER_CHEST,
    [FX_HUMAN_HEAD] = FX_HUMAN_NECK,
    [FX_HUMAN_LEFT_EYE] = FX_HUMAN_HEAD, [FX_HUMAN_RIGHT_EYE] = FX_HUMAN_HEAD, [FX_HUMAN_JAW] = FX_HUMAN_HEAD,
    [FX_HUMAN_LEFT_LOWER_LEG] = FX_HUMAN_LEFT_UPPER_LEG, [FX_HUMAN_LEFT_FOOT] = FX_HUMAN_LEFT_LOWER_LEG, [FX_HUMAN_LEFT_TOES] = FX_HUMAN_LEFT_FOOT,
    [FX_HUMAN_RIGHT_LOWER_LEG] = FX_HUMAN_RIGHT_UPPER_LEG, [FX_HUMAN_RIGHT_FOOT] = FX_HUMAN_RIGHT_LOWER_LEG, [FX_HUMAN_RIGHT_TOES] = FX_HUMAN_RIGHT_FOOT,
    [FX_HUMAN_LEFT_UPPER_ARM] = FX_HUMAN_LEFT_SHOULDER, [FX_HUMAN_LEFT_LOWER_ARM] = FX_HUMAN_LEFT_UPPER_ARM, [FX_HUMAN_LEFT_HAND] = FX_HUMAN_LEFT_LOWER_ARM,
    [FX_HUMAN_RIGHT_UPPER_ARM] = FX_HUMAN_RIGHT_SHOULDER, [FX_HUMAN_RIGHT_LOWER_ARM] = FX_HUMAN_RIGHT_UPPER_ARM, [FX_HUMAN_RIGHT_HAND] = FX_HUMAN_RIGHT_LOWER_ARM,
    [FX_HUMAN_LEFT_THUMB_METACARPAL] = FX_HUMAN_LEFT_HAND, [FX_HUMAN_LEFT_INDEX_PROXIMAL] = FX_HUMAN_LEFT_HAND, [FX_HUMAN_LEFT_MIDDLE_PROXIMAL] = FX_HUMAN_LEFT_HAND,
    [FX_HUMAN_LEFT_RING_PROXIMAL] = FX_HUMAN_LEFT_HAND, [FX_HUMAN_LEFT_LITTLE_PROXIMAL] = FX_HUMAN_LEFT_HAND,
    [FX_HUMAN_RIGHT_THUMB_METACARPAL] = FX_HUMAN_RIGHT_HAND, [FX_HUMAN_RIGHT_INDEX_PROXIMAL] = FX_HUMAN_RIGHT_HAND, [FX_HUMAN_RIGHT_MIDDLE_PROXIMAL] = FX_HUMAN_RIGHT_HAND,
    [FX_HUMAN_RIGHT_RING_PROXIMAL] = FX_HUMAN_RIGHT_HAND, [FX_HUMAN_RIGHT_LITTLE_PROXIMAL] = FX_HUMAN_RIGHT_HAND,
    [FX_HUMAN_LEFT_THUMB_PROXIMAL] = FX_HUMAN_LEFT_THUMB_METACARPAL, [FX_HUMAN_LEFT_THUMB_DISTAL] = FX_HUMAN_LEFT_THUMB_PROXIMAL,
    [FX_HUMAN_LEFT_INDEX_INTERMEDIATE] = FX_HUMAN_LEFT_INDEX_PROXIMAL, [FX_HUMAN_LEFT_INDEX_DISTAL] = FX_HUMAN_LEFT_INDEX_INTERMEDIATE,
    [FX_HUMAN_LEFT_MIDDLE_INTERMEDIATE] = FX_HUMAN_LEFT_MIDDLE_PROXIMAL, [FX_HUMAN_LEFT_MIDDLE_DISTAL] = FX_HUMAN_LEFT_MIDDLE_INTERMEDIATE,
    [FX_HUMAN_LEFT_RING_INTERMEDIATE] = FX_HUMAN_LEFT_RING_PROXIMAL, [FX_HUMAN_LEFT_RING_DISTAL] = FX_HUMAN_LEFT_RING_INTERMEDIATE,
    [FX_HUMAN_LEFT_LITTLE_INTERMEDIATE] = FX_HUMAN_LEFT_LITTLE_PROXIMAL, [FX_HUMAN_LEFT_LITTLE_DISTAL] = FX_HUMAN_LEFT_LITTLE_INTERMEDIATE,
    [FX_HUMAN_RIGHT_THUMB_PROXIMAL] = FX_HUMAN_RIGHT_THUMB_METACARPAL, [FX_HUMAN_RIGHT_THUMB_DISTAL] = FX_HUMAN_RIGHT_THUMB_PROXIMAL,
    [FX_HUMAN_RIGHT_INDEX_INTERMEDIATE] = FX_HUMAN_RIGHT_INDEX_PROXIMAL, [FX_HUMAN_RIGHT_INDEX_DISTAL] = FX_HUMAN_RIGHT_INDEX_INTERMEDIATE,
    [FX_HUMAN_RIGHT_MIDDLE_INTERMEDIATE] = FX_HUMAN_RIGHT_MIDDLE_PROXIMAL, [FX_HUMAN_RIGHT_MIDDLE_DISTAL] = FX_HUMAN_RIGHT_MIDDLE_INTERMEDIATE,
    [FX_HUMAN_RIGHT_RING_INTERMEDIATE] = FX_HUMAN_RIGHT_RING_PROXIMAL, [FX_HUMAN_RIGHT_RING_DISTAL] = FX_HUMAN_RIGHT_RING_INTERMEDIATE,
    [FX_HUMAN_RIGHT_LITTLE_INTERMEDIATE] = FX_HUMAN_RIGHT_LITTLE_PROXIMAL, [FX_HUMAN_RIGHT_LITTLE_DISTAL] = FX_HUMAN_RIGHT_LITTLE_INTERMEDIATE,
};

int32_t human_bone_parent(uint32_t bone) { return bone < FX_HUMAN_BONE_COUNT ? human_bone_parents[bone] : FX_IMPORT_NONE; }

/* `text` as VRM spells a name, or as the engine's snake_case does. */
static bool named(const char *text, const char *spelled)
{
    if (strcmp(text, spelled) == 0) return true;
    if (strchr(text, '_') == NULL) return false;
    for (; *spelled != 0; spelled++, text++) {
        char want = *spelled;
        if (want >= 'A' && want <= 'Z') {
            if (*text++ != '_') return false;
            want = (char)(want - 'A' + 'a');
        }
        if (*text != want) return false;
    }
    return *text == 0;
}

int32_t human_bone_named(const char *name)
{
    for (uint32_t bone = 0; bone < FX_HUMAN_BONE_COUNT; bone++)
        if (named(name, human_bone_names[bone])) return (int32_t)bone;
    return FX_IMPORT_NONE;
}

int32_t preset_named(const char *name)
{
    for (uint32_t preset = 0; preset < FX_PRESET_COUNT; preset++)
        if (named(name, preset_names[preset])) return (int32_t)preset;
    return FX_IMPORT_NONE;
}

const char *fx_import_human_bone_name(uint32_t bone) { return bone < FX_HUMAN_BONE_COUNT ? human_bone_names[bone] : ""; }

const char *fx_import_preset_name(uint32_t preset) { return preset < FX_PRESET_COUNT ? preset_names[preset] : ""; }
