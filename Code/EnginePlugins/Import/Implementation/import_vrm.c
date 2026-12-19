/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* A VRM's avatar, read from the glTF's document as VRM 1.0 says it: a
 * 1.0's from VRMC_vrm, VRMC_springBone and VRMC_node_constraint; a 0.x's
 * from VRM, turned into 1.0's as UniVRM's migration turns it - its presets
 * and thumbs renamed, its weights out of a hundred made out of one, its
 * colours made linear, its vectors from Unity's space, its chains' tails
 * 7 cm past their ends, its licence's name read into permissions. Each
 * material's MToon is read too, a 0.x's turned into 1.0's; and a .vrma's
 * mapping of nodes to bones and expressions. What does not hold is passed
 * over and said in the scene's notes. */

#include <stdio.h>

#include "import_internal.h"

/* A 0.x weight is out of a hundred. */
#define WEIGHT_PERCENT 100.0f
/* A 0.x outline's width is in centimetres. */
#define CENTIMETRES 0.01f
/* A bone's eyes turn ten degrees at most where the file says nothing. */
#define LOOK_DEGREES 10.0f
#define LOOK_RANGE 90.0f
#define LOOK_EYE_HEIGHT 0.06f
#define QUEUE_REACH 9

typedef struct vrm_reading {
    import_context *context;
    const gltf_document *document;
    fx_import_scene *scene;
    fx_import_avatar *avatar;
} vrm_reading;

/* ------------------------------------------------------------- small reads */

static const char *kept_text(vrm_reading *reading, const char *text)
{
    char *out = arena_text(reading->context->keep, text, strlen(text));
    if (out == NULL) import_fail(reading->context, FX_IMPORT_OUT_OF_MEMORY);
    return out;
}

/* A string, kept; "" for anything else. */
static const char *string_of(vrm_reading *reading, const json_value *value) { return kept_text(reading, json_string(value, "")); }

/* What the file says, as it says it: a string as it is, anything else as JSON. */
static const char *said_of(vrm_reading *reading, const json_value *value)
{
    if (value->kind == JSON_STRING) return kept_text(reading, value->as.text);
    char *out = arena_text(reading->context->keep, value->source, value->source_length);
    if (out == NULL) import_fail(reading->context, FX_IMPORT_OUT_OF_MEMORY);
    return out;
}

/* An array's strings, kept; what is not one passed over. */
static const char *const *strings_of(vrm_reading *reading, const json_value *value, uint32_t *count)
{
    const char **out = KEEP_ARRAY(reading->context, const char *, value->count + 1);
    uint32_t made = 0;
    for (uint32_t at = 0; at < value->count; at++)
        if (json_at(value, at)->kind == JSON_STRING) out[made++] = kept_text(reading, json_at(value, at)->as.text);
    *count = made;
    return out;
}

/* A number that is finite, or `fallback`. */
static float finite_or(const json_value *value, float fallback)
{
    float held = json_float(value, fallback);
    return isfinite(held) ? held : fallback;
}

/* Three numbers where the array has three, else `fallback`'s. */
static void triple_of(const json_value *value, const float *fallback, float *out)
{
    for (uint32_t at = 0; at < 3; at++) out[at] = value->count >= 3 ? finite_or(json_at(value, at), fallback[at]) : fallback[at];
}

/* Up to four numbers of an array, the rest `fallback`'s. */
static void four_of(const json_value *value, const float *fallback, float *out)
{
    for (uint32_t at = 0; at < 4; at++) out[at] = at < value->count ? json_float(json_at(value, at), fallback[at]) : fallback[at];
}

/* A 0.x vector - { "x", "y", "z" } in Unity's space - in the model's: its z
 * turned round, as the model's front is Unity's back. */
static void unity_vector(const json_value *value, const float *fallback, float *out)
{
    if (!json_is(value)) {
        memcpy(out, fallback, sizeof(float) * 3);
        return;
    }
    out[0] = json_float(json_get(value, "x"), fallback[0]);
    out[1] = json_float(json_get(value, "y"), fallback[1]);
    out[2] = -json_float(json_get(value, "z"), -fallback[2]);
}

/* The member of `names` the spec spells `text`, or -1. */
static int32_t spelled(const char *text, const char *const *names, uint32_t count)
{
    for (uint32_t at = 0; at < count; at++)
        if (strcmp(text, names[at]) == 0) return (int32_t)at;
    return -1;
}

#define SPELLED(text, names) spelled((text), (names), (uint32_t)(sizeof(names) / sizeof((names)[0])))

/* ------------------------------------------------------------------ meta */

static const char *const avatar_permissions[] = { "onlyAuthor", "onlySeparatelyLicensedPerson", "everyone" };
static const char *const commercial_usages[] = { "personalNonProfit", "personalProfit", "corporation" };
static const char *const credit_notations[] = { "required", "unnecessary" };
static const char *const modifications[] = { "prohibited", "allowModification", "allowModificationRedistribution" };

static fx_import_permission is_value(uint32_t value)
{
    fx_import_permission out = { FX_SAID_IS, value, "" };
    return out;
}

static fx_import_permission unknown_value(const char *text)
{
    fx_import_permission out = { FX_SAID_UNKNOWN, 0, text };
    return out;
}

/* A 1.0 permission that is true or false. */
static fx_import_permission flag_of(vrm_reading *reading, const json_value *value, bool fallback)
{
    if (!json_is(value)) return is_value(fallback);
    if (value->kind == JSON_TRUE || value->kind == JSON_FALSE) return is_value(value->kind == JSON_TRUE);
    return unknown_value(said_of(reading, value));
}

/* A 1.0 permission that is one of `names`, by the spec's spelling. */
static fx_import_permission choice_of(vrm_reading *reading, const json_value *value, uint32_t fallback, const char *const *names, uint32_t count)
{
    if (!json_is(value)) return is_value(fallback);
    if (value->kind == JSON_STRING) {
        int32_t held = spelled(value->as.text, names, count);
        if (held >= 0) return is_value((uint32_t)held);
    }
    return unknown_value(said_of(reading, value));
}

#define CHOICE_OF(reading, value, fallback, names) choice_of((reading), (value), (fallback), (names), (uint32_t)(sizeof(names) / sizeof((names)[0])))

/* A 0.x permission by its own spellings, each paired with 1.0's value. */
typedef struct old_spelling {
    const char *text;
    uint32_t value;
} old_spelling;

static fx_import_permission picked_of(vrm_reading *reading, const json_value *value, uint32_t fallback, const old_spelling *table, uint32_t count)
{
    if (!json_is(value)) return is_value(fallback);
    if (value->kind == JSON_STRING)
        for (uint32_t at = 0; at < count; at++)
            if (strcmp(value->as.text, table[at].text) == 0) return is_value(table[at].value);
    return unknown_value(said_of(reading, value));
}

#define PICKED_OF(reading, value, fallback, table) picked_of((reading), (value), (fallback), (table), (uint32_t)(sizeof(table) / sizeof((table)[0])))

static void meta_one(vrm_reading *reading, const json_value *given)
{
    fx_import_vrm_meta *meta = &reading->avatar->meta;
    meta->name = string_of(reading, json_get(given, "name"));
    meta->version = string_of(reading, json_get(given, "version"));
    meta->authors = strings_of(reading, json_get(given, "authors"), &meta->author_count);
    meta->copyright = string_of(reading, json_get(given, "copyrightInformation"));
    meta->contact = string_of(reading, json_get(given, "contactInformation"));
    meta->references = strings_of(reading, json_get(given, "references"), &meta->reference_count);
    meta->third_party_licenses = string_of(reading, json_get(given, "thirdPartyLicenses"));
    meta->license_url = string_of(reading, json_get(given, "licenseUrl"));
    meta->license_name = "";
    meta->other_license_url = string_of(reading, json_get(given, "otherLicenseUrl"));
    meta->other_permission_url = "";
    meta->avatar_permission = CHOICE_OF(reading, json_get(given, "avatarPermission"), FX_AVATAR_ONLY_AUTHOR, avatar_permissions);
    meta->allow_excessively_violent_usage = flag_of(reading, json_get(given, "allowExcessivelyViolentUsage"), false);
    meta->allow_excessively_sexual_usage = flag_of(reading, json_get(given, "allowExcessivelySexualUsage"), false);
    meta->commercial_usage = CHOICE_OF(reading, json_get(given, "commercialUsage"), FX_COMMERCIAL_PERSONAL_NON_PROFIT, commercial_usages);
    meta->allow_political_or_religious_usage = flag_of(reading, json_get(given, "allowPoliticalOrReligiousUsage"), false);
    meta->allow_antisocial_or_hate_usage = flag_of(reading, json_get(given, "allowAntisocialOrHateUsage"), false);
    meta->credit_notation = CHOICE_OF(reading, json_get(given, "creditNotation"), FX_CREDIT_REQUIRED, credit_notations);
    meta->allow_redistribution = flag_of(reading, json_get(given, "allowRedistribution"), false);
    meta->modification = CHOICE_OF(reading, json_get(given, "modification"), FX_MODIFICATION_PROHIBITED, modifications);
    meta->thumbnail = FX_IMPORT_NONE;
    const json_value *thumbnail = json_get(given, "thumbnailImage");
    if (json_is(thumbnail)) {
        uint32_t at;
        if (json_uint(thumbnail, &at) && at < reading->scene->image_count) meta->thumbnail = (int32_t)at;
        if (meta->thumbnail == FX_IMPORT_NONE)
            import_note(reading->context, "the avatar's picture is %s, which is no picture of the model's", said_of(reading, thumbnail));
    }
    if (meta->name[0] == 0) import_note(reading->context, "the avatar's meta gives no name, which VRM 1.0 asks for");
    if (meta->author_count == 0) import_note(reading->context, "the avatar's meta names no author, which VRM 1.0 asks for");
    if (meta->license_url[0] == 0) import_note(reading->context, "the avatar's meta gives no licence, which VRM 1.0 asks for");
}

/* What 0.x's licence, by its name, allows. A Creative Commons one may be
 * handed on - changed or not, as it says - and names its author unless it
 * is CC0, and is not for money where it is NC. Another's is at
 * otherLicenseUrl, so what it allows is not known here. */
static void licence_zero(vrm_reading *reading, const json_value *given)
{
    fx_import_vrm_meta *meta = &reading->avatar->meta;
    if (!json_is(given)) return;
    if (given->kind != JSON_STRING) {
        const char *what = said_of(reading, given);
        meta->allow_redistribution = unknown_value(what);
        meta->modification = unknown_value(what);
        return;
    }
    meta->license_name = kept_text(reading, given->as.text);
    if (strcmp(given->as.text, "Redistribution_Prohibited") == 0) return;
    static const struct {
        const char *name;
        uint32_t credit;
        bool changed;
        bool not_for_money;
    } creative_commons[] = {
        { "CC0", FX_CREDIT_UNNECESSARY, true, false },  { "CC_BY", FX_CREDIT_REQUIRED, true, false },
        { "CC_BY_NC", FX_CREDIT_REQUIRED, true, true }, { "CC_BY_SA", FX_CREDIT_REQUIRED, true, false },
        { "CC_BY_NC_SA", FX_CREDIT_REQUIRED, true, true }, { "CC_BY_ND", FX_CREDIT_REQUIRED, false, false },
        { "CC_BY_NC_ND", FX_CREDIT_REQUIRED, false, true },
    };
    for (size_t at = 0; at < sizeof creative_commons / sizeof creative_commons[0]; at++) {
        if (strcmp(given->as.text, creative_commons[at].name) != 0) continue;
        meta->credit_notation = is_value(creative_commons[at].credit);
        meta->allow_redistribution = is_value(true);
        meta->modification = is_value(creative_commons[at].changed ? FX_MODIFICATION_ALLOW_REDISTRIBUTION : FX_MODIFICATION_PROHIBITED);
        if (creative_commons[at].not_for_money && meta->commercial_usage.said == FX_SAID_IS && meta->commercial_usage.value == FX_COMMERCIAL_PERSONAL_PROFIT)
            meta->commercial_usage = is_value(FX_COMMERCIAL_PERSONAL_NON_PROFIT);
        return;
    }
    meta->allow_redistribution = unknown_value(meta->license_name);
    meta->modification = unknown_value(meta->license_name);
}

/* The picture texture `index` shows, or FX_IMPORT_NONE. */
static int32_t image_of_texture(vrm_reading *reading, int64_t index)
{
    if (index < 0 || index > INT32_MAX) return FX_IMPORT_NONE;
    int32_t source = json_index(json_get(json_at(reading->document->textures, (uint32_t)index), "source"));
    return source >= 0 && (uint32_t)source < reading->scene->image_count ? source : FX_IMPORT_NONE;
}

static void meta_zero(vrm_reading *reading, const json_value *given)
{
    fx_import_vrm_meta *meta = &reading->avatar->meta;
    static const old_spelling allow[] = { { "Disallow", 0 }, { "Allow", 1 } };
    static const old_spelling users[] = {
        { "OnlyAuthor", FX_AVATAR_ONLY_AUTHOR }, { "ExplicitlyLicensedPerson", FX_AVATAR_ONLY_SEPARATELY_LICENSED_PERSON }, { "Everyone", FX_AVATAR_EVERYONE },
    };
    /* Making money with it, as 0.x allows it, is by a person: what a company may do it does not say. */
    static const old_spelling money[] = { { "Disallow", FX_COMMERCIAL_PERSONAL_NON_PROFIT }, { "Allow", FX_COMMERCIAL_PERSONAL_PROFIT } };
    const char *author = string_of(reading, json_get(given, "author"));
    const char *reference = string_of(reading, json_get(given, "reference"));
    meta->name = string_of(reading, json_get(given, "title"));
    meta->version = string_of(reading, json_get(given, "version"));
    const char **authors = KEEP_ARRAY(reading->context, const char *, 1);
    authors[0] = author;
    meta->authors = authors;
    meta->author_count = author[0] != 0;
    meta->copyright = "";
    meta->contact = string_of(reading, json_get(given, "contactInformation"));
    const char **references = KEEP_ARRAY(reading->context, const char *, 1);
    references[0] = reference;
    meta->references = references;
    meta->reference_count = reference[0] != 0;
    meta->third_party_licenses = "";
    meta->license_url = "";
    meta->license_name = "";
    meta->other_license_url = string_of(reading, json_get(given, "otherLicenseUrl"));
    meta->other_permission_url = string_of(reading, json_get(given, "otherPermissionUrl"));
    meta->avatar_permission = PICKED_OF(reading, json_get(given, "allowedUserName"), FX_AVATAR_ONLY_AUTHOR, users);
    meta->allow_excessively_violent_usage = PICKED_OF(reading, json_get(given, "violentUssageName"), 0, allow);
    meta->allow_excessively_sexual_usage = PICKED_OF(reading, json_get(given, "sexualUssageName"), 0, allow);
    meta->commercial_usage = PICKED_OF(reading, json_get(given, "commercialUssageName"), FX_COMMERCIAL_PERSONAL_NON_PROFIT, money);
    fx_import_permission unsaid = { FX_SAID_UNSAID, 0, "" };
    meta->allow_political_or_religious_usage = unsaid;
    meta->allow_antisocial_or_hate_usage = unsaid;
    meta->credit_notation = is_value(FX_CREDIT_REQUIRED);
    meta->allow_redistribution = is_value(0);
    meta->modification = is_value(FX_MODIFICATION_PROHIBITED);
    meta->thumbnail = FX_IMPORT_NONE;
    int64_t texture;
    if (json_int(json_get(given, "texture"), &texture) && texture >= 0) {
        meta->thumbnail = image_of_texture(reading, texture);
        if (meta->thumbnail == FX_IMPORT_NONE)
            import_note(reading->context, "the avatar's picture is the texture %lld, which shows no picture of the model's", (long long)texture);
    }
    licence_zero(reading, json_get(given, "licenseName"));
}

/* ------------------------------------------------------------------ bones */

/* `bone` is `given`, a node - where it is one of the model's, and no other bone is it already. */
static void place_bone(vrm_reading *reading, int32_t *bones, uint32_t bone, const char *name, const json_value *given)
{
    import_context *context = reading->context;
    uint32_t at;
    if (!json_uint(given, &at)) {
        import_note(context, "the bone %s is %s, which is no node", name, said_of(reading, given));
        return;
    }
    if (at >= reading->scene->node_count) {
        import_note(context, "the bone %s is the node %u, and the model has %u", name, at, reading->scene->node_count);
        return;
    }
    if (bones[bone] != FX_IMPORT_NONE) {
        import_note(context, "the bone %s is given twice: the first is kept", name);
        return;
    }
    for (uint32_t other = 0; other < FX_HUMAN_BONE_COUNT; other++)
        if (bones[other] == (int32_t)at) {
            import_note(context, "the node %u is %s and %s: it is kept as %s", at, human_bone_names[other], name, human_bone_names[other]);
            return;
        }
    bones[bone] = (int32_t)at;
}

static void bones_one(vrm_reading *reading, const json_value *given)
{
    for (uint32_t at = 0; given->kind == JSON_OBJECT && at < given->count; at++) {
        const json_member *member = &given->as.members[at];
        int32_t bone = SPELLED(member->key, human_bone_names);
        if (bone < 0) {
            import_note(reading->context, "%s is not a bone VRM 1.0 has: it is passed over", member->key);
            continue;
        }
        place_bone(reading, reading->avatar->human_bones, (uint32_t)bone, member->key, json_get(&member->value, "node"));
    }
}

/* 0.x's name for a bone. Its thumb's three bones are one further out than
 * 1.0's: its first is 1.0's metacarpal. */
static int32_t bone_zero(const char *name)
{
    static const struct {
        const char *name;
        uint32_t bone;
    } moved[] = {
        { "leftThumbProximal", FX_HUMAN_LEFT_THUMB_METACARPAL }, { "leftThumbIntermediate", FX_HUMAN_LEFT_THUMB_PROXIMAL },
        { "rightThumbProximal", FX_HUMAN_RIGHT_THUMB_METACARPAL }, { "rightThumbIntermediate", FX_HUMAN_RIGHT_THUMB_PROXIMAL },
    };
    for (size_t at = 0; at < sizeof moved / sizeof moved[0]; at++)
        if (strcmp(name, moved[at].name) == 0) return (int32_t)moved[at].bone;
    size_t length = strlen(name);
    if (length >= 15 && strcmp(name + length - 15, "ThumbMetacarpal") == 0) return FX_IMPORT_NONE;
    return SPELLED(name, human_bone_names);
}

static void bones_zero(vrm_reading *reading, const json_value *given)
{
    for (uint32_t at = 0; at < given->count; at++) {
        const json_value *value = json_at(given, at);
        const char *name = json_string(json_get(value, "bone"), NULL);
        if (name == NULL) {
            import_note(reading->context, "a bone is %s, which names none: it is passed over", said_of(reading, value));
            continue;
        }
        int32_t bone = bone_zero(name);
        if (bone < 0) {
            import_note(reading->context, "%s is not a bone VRM 0.x has: it is passed over", name);
            continue;
        }
        place_bone(reading, reading->avatar->human_bones, (uint32_t)bone, name, json_get(value, "node"));
    }
}

/* Whether node `at` is somewhere under `above`. */
static bool is_under(const fx_import_scene *scene, uint32_t at, uint32_t above)
{
    uint32_t steps = 0;
    for (int32_t up = scene->nodes[at].parent; up >= 0; up = scene->nodes[up].parent) {
        if ((uint32_t)up == above) return true;
        if (steps++ > scene->node_count) return false;
    }
    return false;
}

static bool bone_required(uint32_t bone, uint32_t version)
{
    switch (bone) {
    case FX_HUMAN_HIPS: case FX_HUMAN_SPINE: case FX_HUMAN_HEAD:
    case FX_HUMAN_LEFT_UPPER_LEG: case FX_HUMAN_LEFT_LOWER_LEG: case FX_HUMAN_LEFT_FOOT:
    case FX_HUMAN_RIGHT_UPPER_LEG: case FX_HUMAN_RIGHT_LOWER_LEG: case FX_HUMAN_RIGHT_FOOT:
    case FX_HUMAN_LEFT_UPPER_ARM: case FX_HUMAN_LEFT_LOWER_ARM: case FX_HUMAN_LEFT_HAND:
    case FX_HUMAN_RIGHT_UPPER_ARM: case FX_HUMAN_RIGHT_LOWER_ARM: case FX_HUMAN_RIGHT_HAND: return true;
    case FX_HUMAN_CHEST: case FX_HUMAN_NECK: return version == 0;
    default: return false;
    }
}

/* Each bone VRM asks for there, and each under the one it hangs from. */
static void check_bones(vrm_reading *reading)
{
    const fx_import_avatar *avatar = reading->avatar;
    for (uint32_t bone = 0; bone < FX_HUMAN_BONE_COUNT; bone++) {
        int32_t at = avatar->human_bones[bone];
        if (at < 0) {
            if (bone_required(bone, avatar->version))
                import_note(reading->context, "the avatar has no %s, which VRM %s asks for", human_bone_names[bone], avatar->version == 0 ? "0.x" : "1.0");
            continue;
        }
        for (int32_t up = human_bone_parent(bone); up >= 0; up = human_bone_parent((uint32_t)up)) {
            int32_t above = avatar->human_bones[up];
            if (above < 0) continue;
            if (!is_under(reading->scene, (uint32_t)at, (uint32_t)above))
                import_note(reading->context, "the bone %s is not under %s, which it hangs from", human_bone_names[bone], human_bone_names[up]);
            break;
        }
    }
}

/* ------------------------------------------------------------ expressions */

static const char *const color_kinds[] = { "color", "emissionColor", "shadeColor", "matcapColor", "rimColor", "outlineColor" };
static const char *const overrides[] = { "none", "block", "blend" };

/* The expressions as they are read, in the file's order. */
typedef struct expression_list {
    list items;
} expression_list;

static bool expression_named(const expression_list *made, const char *name)
{
    const fx_import_expression *items = LIST_AT(made->items, fx_import_expression);
    for (uint32_t at = 0; at < made->items.count; at++)
        if (strcmp(items[at].name, name) == 0) return true;
    return false;
}

/* The presets first, in their order, then the avatar's own as they were. */
static void keep_expressions(vrm_reading *reading, const expression_list *made)
{
    fx_import_expression *out = KEEP_ARRAY(reading->context, fx_import_expression, made->items.count + 1);
    const fx_import_expression *items = LIST_AT(made->items, fx_import_expression);
    uint32_t count = 0;
    for (int32_t preset = 0; preset < FX_PRESET_COUNT; preset++)
        for (uint32_t at = 0; at < made->items.count; at++)
            if (items[at].preset == preset) out[count++] = items[at];
    for (uint32_t at = 0; at < made->items.count; at++)
        if (items[at].preset == FX_IMPORT_NONE) out[count++] = items[at];
    reading->avatar->expressions = out;
    reading->avatar->expression_count = count;
}

static uint32_t override_of(const json_value *given)
{
    const char *text = json_string(given, NULL);
    int32_t held = text != NULL ? SPELLED(text, overrides) : -1;
    return held >= 0 ? (uint32_t)held : FX_OVERRIDE_NONE;
}

/* A node or material an expression's bind names, where it is one of the model's. */
static bool bound_index(vrm_reading *reading, const char *name, const json_value *given, uint32_t count, const char *what, uint32_t *out)
{
    if (!json_uint(given, out)) {
        import_note(reading->context, "the expression %s binds a %s that is %s, which is none", name, what, said_of(reading, given));
        return false;
    }
    if (*out >= count) {
        import_note(reading->context, "the expression %s binds the %s %u, and the model has %u", name, what, *out, count);
        return false;
    }
    return true;
}

static fx_import_expression expression_one(vrm_reading *reading, const json_value *given, const char *name, int32_t preset)
{
    import_context *context = reading->context;
    fx_import_expression out;
    memset(&out, 0, sizeof out);
    out.name = kept_text(reading, name);
    out.preset = preset;
    out.binary = json_bool(json_get(given, "isBinary"), false);
    out.override_blink = override_of(json_get(given, "overrideBlink"));
    out.override_look_at = override_of(json_get(given, "overrideLookAt"));
    out.override_mouth = override_of(json_get(given, "overrideMouth"));

    const json_value *morph_binds = json_get(given, "morphTargetBinds");
    fx_import_morph_bind *morphs = KEEP_ARRAY(context, fx_import_morph_bind, morph_binds->count + 1);
    for (uint32_t at = 0; at < morph_binds->count; at++) {
        const json_value *bind = json_at(morph_binds, at);
        fx_import_morph_bind *made = &morphs[out.morph_count];
        if (!bound_index(reading, name, json_get(bind, "node"), reading->scene->node_count, "node", &made->node)) continue;
        if (!json_uint(json_get(bind, "index"), &made->index)) {
            import_note(context, "the expression %s binds a morph that is %s, which is none", name, said_of(reading, json_get(bind, "index")));
            continue;
        }
        made->weight = clampf(json_float(json_get(bind, "weight"), 0), 0, 1);
        out.morph_count++;
    }
    out.morphs = morphs;

    const json_value *color_binds = json_get(given, "materialColorBinds");
    fx_import_color_bind *colors = KEEP_ARRAY(context, fx_import_color_bind, color_binds->count + 1);
    for (uint32_t at = 0; at < color_binds->count; at++) {
        const json_value *bind = json_at(color_binds, at);
        fx_import_color_bind *made = &colors[out.color_count];
        if (!bound_index(reading, name, json_get(bind, "material"), reading->scene->material_count, "material", &made->material)) continue;
        const char *kind = json_string(json_get(bind, "type"), "");
        int32_t held = SPELLED(kind, color_kinds);
        if (held < 0) {
            import_note(context, "the expression %s changes a colour that is %s, which VRM 1.0 has not", name, said_of(reading, json_get(bind, "type")));
            continue;
        }
        made->kind = (uint32_t)held;
        static const float opaque_black[4] = { 0, 0, 0, 1 };
        four_of(json_get(bind, "targetValue"), opaque_black, made->value);
        out.color_count++;
    }
    out.colors = colors;

    const json_value *texture_binds = json_get(given, "textureTransformBinds");
    fx_import_texture_bind *textures = KEEP_ARRAY(context, fx_import_texture_bind, texture_binds->count + 1);
    for (uint32_t at = 0; at < texture_binds->count; at++) {
        const json_value *bind = json_at(texture_binds, at);
        fx_import_texture_bind *made = &textures[out.texture_count];
        if (!bound_index(reading, name, json_get(bind, "material"), reading->scene->material_count, "material", &made->material)) continue;
        static const float unit_scale[4] = { 1, 1, 0, 0 }, no_offset[4] = { 0, 0, 0, 0 };
        float scale[4], offset[4];
        four_of(json_get(bind, "scale"), unit_scale, scale);
        four_of(json_get(bind, "offset"), no_offset, offset);
        made->scale[0] = scale[0], made->scale[1] = scale[1];
        made->offset[0] = offset[0], made->offset[1] = offset[1];
        out.texture_count++;
    }
    out.textures = textures;
    return out;
}

static void expressions_one(vrm_reading *reading, const json_value *given)
{
    expression_list made = { { 0 } };
    const json_value *presets = json_get(given, "preset");
    for (uint32_t at = 0; presets->kind == JSON_OBJECT && at < presets->count; at++) {
        const json_member *member = &presets->as.members[at];
        int32_t preset = SPELLED(member->key, preset_names);
        if (preset < 0) {
            import_note(reading->context, "%s is not an expression VRM 1.0 has: it is passed over", member->key);
            continue;
        }
        if (expression_named(&made, member->key)) {
            import_note(reading->context, "the expression %s is given twice: the first is kept", member->key);
            continue;
        }
        *LIST_PUSH(reading->context->scratch, &made.items, fx_import_expression) = expression_one(reading, &member->value, member->key, preset);
    }
    const json_value *custom = json_get(given, "custom");
    for (uint32_t at = 0; custom->kind == JSON_OBJECT && at < custom->count; at++) {
        const json_member *member = &custom->as.members[at];
        if (SPELLED(member->key, preset_names) >= 0 || expression_named(&made, member->key)) {
            import_note(reading->context, "the expression %s is given twice: the first is kept", member->key);
            continue;
        }
        *LIST_PUSH(reading->context->scratch, &made.items, fx_import_expression) = expression_one(reading, &member->value, member->key, FX_IMPORT_NONE);
    }
    keep_expressions(reading, &made);
}

/* 0.x's preset names, as 1.0's: joy is happy, a is aa. */
static int32_t preset_zero(const char *name)
{
    static const struct {
        const char *name;
        uint32_t preset;
    } table[] = {
        { "joy", FX_PRESET_HAPPY }, { "angry", FX_PRESET_ANGRY }, { "sorrow", FX_PRESET_SAD }, { "fun", FX_PRESET_RELAXED },
        { "a", FX_PRESET_AA }, { "i", FX_PRESET_IH }, { "u", FX_PRESET_OU }, { "e", FX_PRESET_EE }, { "o", FX_PRESET_OH },
        { "blink", FX_PRESET_BLINK }, { "blink_l", FX_PRESET_BLINK_LEFT }, { "blink_r", FX_PRESET_BLINK_RIGHT },
        { "lookup", FX_PRESET_LOOK_UP }, { "lookdown", FX_PRESET_LOOK_DOWN }, { "lookleft", FX_PRESET_LOOK_LEFT },
        { "lookright", FX_PRESET_LOOK_RIGHT }, { "neutral", FX_PRESET_NEUTRAL },
    };
    for (size_t at = 0; at < sizeof table / sizeof table[0]; at++) {
        const char *want = table[at].name, *text = name;
        while (*want != 0 && (*text | 0x20) == *want) want++, text++;
        if (*want == 0 && *text == 0) return (int32_t)table[at].preset;
    }
    return FX_IMPORT_NONE;
}

static bool same_ignoring_case(const char *first, const char *second)
{
    for (; *first != 0 && *second != 0; first++, second++)
        if ((*first | 0x20) != (*second | 0x20)) return false;
    return *first == *second;
}

/* 0.x's material property for a colour, as 1.0's kind. */
static int32_t color_zero(const char *property)
{
    static const struct {
        const char *name;
        uint32_t kind;
    } table[] = {
        { "_Color", FX_COLOR_BASE }, { "_EmissionColor", FX_COLOR_EMISSION }, { "_ShadeColor", FX_COLOR_SHADE },
        { "_RimColor", FX_COLOR_RIM }, { "_OutlineColor", FX_COLOR_OUTLINE },
    };
    for (size_t at = 0; at < sizeof table / sizeof table[0]; at++)
        if (strcmp(property, table[at].name) == 0) return (int32_t)table[at].kind;
    return -1;
}

/* The first of the model's materials called `name`, as the file names it. */
static int32_t material_named(vrm_reading *reading, const char *name)
{
    const json_value *materials = reading->document->materials;
    for (uint32_t at = 0; at < materials->count; at++)
        if (strcmp(json_string(json_get(json_at(materials, at), "name"), ""), name) == 0) return (int32_t)at;
    return FX_IMPORT_NONE;
}

/* 0.x's blend shape groups as 1.0's expressions: a preset by its 0.x name,
 * one of its own - unknown - by the group's. */
static void expressions_zero(vrm_reading *reading, const json_value *given)
{
    import_context *context = reading->context;
    const fx_import_scene *scene = reading->scene;
    expression_list made = { { 0 } };
    for (uint32_t index = 0; index < given->count; index++) {
        const json_value *group = json_at(given, index);
        const char *preset_name = json_string(json_get(group, "presetName"), "unknown");
        int32_t preset = preset_zero(preset_name);
        const char *own = json_string(json_get(group, "name"), "");
        if (preset < 0 && !same_ignoring_case(preset_name, "unknown"))
            import_note(context, "%s is not a blend shape VRM 0.x has: it is the avatar's own", preset_name);
        const char *name = preset >= 0 ? preset_names[preset] : own;
        if (name[0] == 0) {
            import_note(context, "a blend shape group has no name: it is passed over");
            continue;
        }
        if (expression_named(&made, name)) {
            import_note(context, "the expression %s is given twice: the first is kept", name);
            continue;
        }
        fx_import_expression out;
        memset(&out, 0, sizeof out);
        out.name = kept_text(reading, name);
        out.preset = preset;
        out.binary = json_bool(json_get(group, "isBinary"), false);

        list morphs = { 0 };
        const json_value *binds = json_get(group, "binds");
        for (uint32_t at = 0; at < binds->count; at++) {
            const json_value *bind = json_at(binds, at);
            uint32_t mesh, morph;
            if (!json_uint(json_get(bind, "mesh"), &mesh) || !json_uint(json_get(bind, "index"), &morph)) continue;
            if (mesh >= scene->mesh_count) {
                import_note(context, "the expression %s binds a morph of the mesh %u, and the model has %u", name, mesh, scene->mesh_count);
                continue;
            }
            /* A weight out of a hundred, on each node that draws the mesh. */
            float weight = clampf(json_float(json_get(bind, "weight"), 0) / WEIGHT_PERCENT, 0, 1);
            for (uint32_t node = 0; node < scene->node_count; node++)
                if (scene->nodes[node].mesh == (int32_t)mesh) *LIST_PUSH(context->scratch, &morphs, fx_import_morph_bind) = (fx_import_morph_bind){ node, morph, weight };
        }
        list colors = { 0 }, textures = { 0 };
        const json_value *values = json_get(group, "materialValues");
        for (uint32_t at = 0; at < values->count; at++) {
            const json_value *value = json_at(values, at);
            const char *material_name = json_string(json_get(value, "materialName"), NULL);
            if (material_name == NULL) continue;
            int32_t material = material_named(reading, material_name);
            if (material < 0) {
                import_note(context, "the expression %s changes the material %s, which the model has not", name, material_name);
                continue;
            }
            const char *property = json_string(json_get(value, "propertyName"), NULL);
            if (property == NULL) continue;
            static const float opaque_black[4] = { 0, 0, 0, 1 };
            float target[4];
            four_of(json_get(value, "targetValue"), opaque_black, target);
            if (strcmp(property, "_MainTex_ST") == 0) {
                /* Unity's picture starts at its bottom, glTF's at its top. */
                *LIST_PUSH(context->scratch, &textures, fx_import_texture_bind) =
                    (fx_import_texture_bind){ (uint32_t)material, { target[0], target[1] }, { target[2], 1 - target[1] - target[3] } };
                continue;
            }
            int32_t kind = color_zero(property);
            if (kind < 0) {
                import_note(context, "the expression %s changes %s, which VRM 1.0 has not: it is passed over", name, property);
                continue;
            }
            /* 0.x's colours are as the screen shows them; 1.0's are linear. */
            *LIST_PUSH(context->scratch, &colors, fx_import_color_bind) = (fx_import_color_bind){
                (uint32_t)material, (uint32_t)kind, { srgb_to_linear(target[0]), srgb_to_linear(target[1]), srgb_to_linear(target[2]), target[3] }
            };
        }
        fx_import_morph_bind *kept_morphs = KEEP_ARRAY(context, fx_import_morph_bind, morphs.count + 1);
        fx_import_color_bind *kept_colors = KEEP_ARRAY(context, fx_import_color_bind, colors.count + 1);
        fx_import_texture_bind *kept_textures = KEEP_ARRAY(context, fx_import_texture_bind, textures.count + 1);
        if (morphs.count > 0) memcpy(kept_morphs, morphs.items, sizeof(fx_import_morph_bind) * morphs.count);
        if (colors.count > 0) memcpy(kept_colors, colors.items, sizeof(fx_import_color_bind) * colors.count);
        if (textures.count > 0) memcpy(kept_textures, textures.items, sizeof(fx_import_texture_bind) * textures.count);
        out.morphs = kept_morphs, out.morph_count = morphs.count;
        out.colors = kept_colors, out.color_count = colors.count;
        out.textures = kept_textures, out.texture_count = textures.count;
        *LIST_PUSH(context->scratch, &made.items, fx_import_expression) = out;
    }
    keep_expressions(reading, &made);
}

/* ------------------------------------------------------- look, first person */

/* `map`, where it holds: one that ends at too few degrees, or at none, ends
 * at ninety, and one that goes nowhere a number says goes as far as `scale`. */
static fx_import_range_map range_of(vrm_reading *reading, float input_max, float output_scale, const char *name, float scale)
{
    fx_import_range_map out = { input_max, output_scale };
    if (!isfinite(out.input_max) || out.input_max < 0.001f) {
        import_note(reading->context, "the look's %s map ends at %g degrees: it ends at 90", name, (double)out.input_max);
        out.input_max = LOOK_RANGE;
    }
    if (!isfinite(out.output_scale)) {
        import_note(reading->context, "the look's %s map goes as far as %g: it goes as far as %g", name, (double)out.output_scale, (double)scale);
        out.output_scale = scale;
    }
    return out;
}

static fx_import_range_map range_one(vrm_reading *reading, const json_value *given, const char *name, float scale)
{
    return range_of(reading, json_float(json_get(given, "inputMaxValue"), LOOK_RANGE), json_float(json_get(given, "outputScale"), scale), name, scale);
}

static void look_at_one(vrm_reading *reading, const json_value *given)
{
    fx_import_look_at *look = &reading->avatar->look_at;
    const char *kind = json_string(json_get(given, "type"), NULL);
    if (kind != NULL) {
        if (strcmp(kind, "expression") == 0) look->expression = 1;
        else if (strcmp(kind, "bone") != 0) import_note(reading->context, "the avatar looks by %s, which VRM 1.0 has not: it looks by its eye bones", kind);
    }
    const json_value *offset = json_get(given, "offsetFromHeadBone");
    if (json_is(offset)) {
        float held[4] = { look->offset[0], look->offset[1], look->offset[2], 0 };
        four_of(offset, held, held);
        memcpy(look->offset, held, sizeof(float) * 3);
    }
    float scale = look->expression ? 1.0f : LOOK_DEGREES;
    look->horizontal_inner = range_one(reading, json_get(given, "rangeMapHorizontalInner"), "horizontal inner", scale);
    look->horizontal_outer = range_one(reading, json_get(given, "rangeMapHorizontalOuter"), "horizontal outer", scale);
    look->vertical_down = range_one(reading, json_get(given, "rangeMapVerticalDown"), "vertical down", scale);
    look->vertical_up = range_one(reading, json_get(given, "rangeMapVerticalUp"), "vertical up", scale);
}

/* Who sees node `node`'s mesh, unless the avatar said so already. */
static void annotate(vrm_reading *reading, list *made, uint32_t node, uint32_t kind)
{
    const fx_import_mesh_annotation *items = LIST_AT(*made, fx_import_mesh_annotation);
    for (uint32_t at = 0; at < made->count; at++)
        if (items[at].node == node) {
            import_note(reading->context, "who sees the mesh of the node %u is given twice: the first is kept", node);
            return;
        }
    *LIST_PUSH(reading->context->scratch, made, fx_import_mesh_annotation) = (fx_import_mesh_annotation){ node, kind };
}

static void keep_annotations(vrm_reading *reading, const list *made)
{
    fx_import_mesh_annotation *out = KEEP_ARRAY(reading->context, fx_import_mesh_annotation, made->count + 1);
    if (made->count > 0) memcpy(out, made->items, sizeof(fx_import_mesh_annotation) * made->count);
    reading->avatar->first_person = out;
    reading->avatar->annotation_count = made->count;
}

static const char *const first_person_kinds[] = { "auto", "both", "thirdPersonOnly", "firstPersonOnly" };
static const char *const first_person_flags[] = { "Auto", "Both", "ThirdPersonOnly", "FirstPersonOnly" };

static void first_person_one(vrm_reading *reading, const json_value *given)
{
    list made = { 0 };
    const json_value *annotations = json_get(given, "meshAnnotations");
    for (uint32_t at = 0; at < annotations->count; at++) {
        const json_value *annotation = json_at(annotations, at);
        uint32_t node;
        if (!json_uint(json_get(annotation, "node"), &node)) {
            import_note(reading->context, "a first person's mesh is %s, which names no node: it is passed over", said_of(reading, annotation));
            continue;
        }
        if (node >= reading->scene->node_count) {
            import_note(reading->context, "a first person's mesh is the node %u, and the model has %u", node, reading->scene->node_count);
            continue;
        }
        const char *text = json_string(json_get(annotation, "type"), "");
        int32_t kind = SPELLED(text, first_person_kinds);
        if (kind < 0) {
            import_note(reading->context, "the node %u is seen as %s, which VRM 1.0 has not: it is seen as auto", node, text);
            kind = FX_FIRST_PERSON_AUTO;
        }
        annotate(reading, &made, node, (uint32_t)kind);
    }
    keep_annotations(reading, &made);
}

/* Whether a 0.x map's curve - two keys of a time, a value and two slopes -
 * is the straight line from nought to one. */
static bool straight(const json_value *curve)
{
    static const float line[8] = { 0, 0, 0, 1, 1, 1, 1, 0 };
    if (curve->count != 8) return false;
    for (uint32_t at = 0; at < 8; at++) {
        const json_value *item = json_at(curve, at);
        if (item->kind != JSON_NUMBER || fabsf((float)item->as.number - line[at]) > 1e-3f) return false;
    }
    return true;
}

/* A 0.x map: a Unity curve from nought to one, drawn as the straight line it
 * nearly always is and said where it is not, times its ranges. */
static fx_import_range_map curve_zero(vrm_reading *reading, const json_value *given, const char *name, float scale)
{
    const json_value *curve = json_get(given, "curve");
    if (json_is(curve) && !straight(curve)) import_note(reading->context, "the look's %s map is a curve: it is drawn as a straight line", name);
    return range_of(reading, json_float(json_get(given, "xRange"), LOOK_RANGE), json_float(json_get(given, "yRange"), scale), name, scale);
}

/* 0.x's first person, which has its look in it. */
static void first_person_zero(vrm_reading *reading, const json_value *given)
{
    fx_import_avatar *avatar = reading->avatar;
    fx_import_look_at *look = &avatar->look_at;
    const char *kind = json_string(json_get(given, "lookAtTypeName"), NULL);
    if (kind != NULL) {
        if (strcmp(kind, "BlendShape") == 0) look->expression = 1;
        else if (strcmp(kind, "Bone") != 0) import_note(reading->context, "the avatar looks by %s, which VRM 0.x has not: it looks by its eye bones", kind);
    }
    const json_value *offset = json_get(given, "firstPersonBoneOffset");
    if (json_is(offset)) {
        /* Unity's forward is the model's back. */
        look->offset[0] = json_float(json_get(offset, "x"), 0);
        look->offset[1] = json_float(json_get(offset, "y"), 0);
        look->offset[2] = -json_float(json_get(offset, "z"), 0);
    }
    uint32_t bone;
    if (json_uint(json_get(given, "firstPersonBone"), &bone) && avatar->human_bones[FX_HUMAN_HEAD] >= 0 && bone != (uint32_t)avatar->human_bones[FX_HUMAN_HEAD])
        import_note(reading->context, "the first person's bone is the node %u, not the head: the head is taken", bone);
    float scale = look->expression ? 1.0f : LOOK_DEGREES;
    look->horizontal_inner = curve_zero(reading, json_get(given, "lookAtHorizontalInner"), "horizontal inner", scale);
    look->horizontal_outer = curve_zero(reading, json_get(given, "lookAtHorizontalOuter"), "horizontal outer", scale);
    look->vertical_down = curve_zero(reading, json_get(given, "lookAtVerticalDown"), "vertical down", scale);
    look->vertical_up = curve_zero(reading, json_get(given, "lookAtVerticalUp"), "vertical up", scale);

    list made = { 0 };
    const json_value *annotations = json_get(given, "meshAnnotations");
    for (uint32_t at = 0; at < annotations->count; at++) {
        const json_value *annotation = json_at(annotations, at);
        uint32_t mesh;
        if (!json_uint(json_get(annotation, "mesh"), &mesh)) {
            import_note(reading->context, "a first person's mesh is %s, which names none: it is passed over", said_of(reading, annotation));
            continue;
        }
        if (mesh >= reading->scene->mesh_count) {
            import_note(reading->context, "a first person's mesh is the mesh %u, and the model has %u", mesh, reading->scene->mesh_count);
            continue;
        }
        const char *text = json_string(json_get(annotation, "firstPersonFlag"), "Auto");
        int32_t flag = SPELLED(text, first_person_flags);
        if (flag < 0) {
            import_note(reading->context, "the mesh %u is seen as %s, which VRM 0.x has not: it is seen as auto", mesh, text);
            flag = FX_FIRST_PERSON_AUTO;
        }
        for (uint32_t node = 0; node < reading->scene->node_count; node++)
            if (reading->scene->nodes[node].mesh == (int32_t)mesh) annotate(reading, &made, node, (uint32_t)flag);
    }
    keep_annotations(reading, &made);
}

/* --------------------------------------------------------------- springs */

/* The node a spring's `what` names, where it is one of the model's. */
static bool spring_node(vrm_reading *reading, const char *what, const json_value *given, uint32_t *out)
{
    if (!json_uint(given, out)) {
        import_note(reading->context, "%s is the node %s, which is none", what, said_of(reading, given));
        return false;
    }
    if (*out >= reading->scene->node_count) {
        import_note(reading->context, "%s is the node %u, and the model has %u", what, *out, reading->scene->node_count);
        return false;
    }
    return true;
}

/* The collider groups a spring names, where they are the avatar's. */
static const uint32_t *groups_of(vrm_reading *reading, const char *name, const json_value *given, uint32_t *count)
{
    uint32_t *out = KEEP_ARRAY(reading->context, uint32_t, given->count + 1);
    uint32_t made = 0;
    for (uint32_t at = 0; at < given->count; at++) {
        uint32_t group;
        if (json_uint(json_at(given, at), &group) && group < reading->avatar->collider_group_count) out[made++] = group;
        else import_note(reading->context, "the spring %s names the collider group %s, which is none", name, said_of(reading, json_at(given, at)));
    }
    *count = made;
    return out;
}

static fx_import_spring_joint joint_one(uint32_t node, int32_t tail, const json_value *given)
{
    static const float down[3] = { 0, -1, 0 };
    fx_import_spring_joint out;
    out.node = node;
    out.tail = tail;
    out.hit_radius = maxf(0, finite_or(json_get(given, "hitRadius"), 0));
    out.stiffness = maxf(0, finite_or(json_get(given, "stiffness"), 1));
    out.gravity_power = maxf(0, finite_or(json_get(given, "gravityPower"), 0));
    float held[4] = { down[0], down[1], down[2], 0 };
    four_of(json_get(given, "gravityDir"), held, held);
    memcpy(out.gravity_dir, held, sizeof(float) * 3);
    out.drag_force = clampf(finite_or(json_get(given, "dragForce"), 0.5f), 0, 1);
    return out;
}

static void springs_one(vrm_reading *reading, const json_value *given)
{
    import_context *context = reading->context;
    fx_import_avatar *avatar = reading->avatar;
    if (!json_is(given)) return;
    const json_value *colliders = json_get(given, "colliders");
    /* Where each of the file's colliders is among those kept. */
    int32_t *kept_at = SCRATCH_ARRAY(context, int32_t, colliders->count + 1);
    fx_import_collider *made_colliders = KEEP_ZARRAY(context, fx_import_collider, colliders->count + 1);
    uint32_t collider_count = 0;
    for (uint32_t index = 0; index < colliders->count; index++) {
        const json_value *collider = json_at(colliders, index);
        kept_at[index] = FX_IMPORT_NONE;
        char what[48];
        snprintf(what, sizeof what, "the collider %u", index);
        uint32_t node;
        if (!spring_node(reading, what, json_get(collider, "node"), &node)) continue;
        const json_value *shape = json_get(collider, "shape");
        const json_value *sphere = json_get(shape, "sphere"), *capsule = json_get(shape, "capsule");
        fx_import_collider *made = &made_colliders[collider_count];
        static const float origin[4] = { 0, 0, 0, 0 };
        float held[4];
        made->node = node;
        if (json_is(sphere)) {
            four_of(json_get(sphere, "offset"), origin, held);
            memcpy(made->offset, held, sizeof(float) * 3);
            made->radius = maxf(0, finite_or(json_get(sphere, "radius"), 0));
        } else if (json_is(capsule)) {
            made->capsule = 1;
            four_of(json_get(capsule, "offset"), origin, held);
            memcpy(made->offset, held, sizeof(float) * 3);
            made->radius = maxf(0, finite_or(json_get(capsule, "radius"), 0));
            four_of(json_get(capsule, "tail"), origin, held);
            memcpy(made->tail, held, sizeof(float) * 3);
        } else {
            import_note(context, "%s is neither a sphere nor a capsule: it is passed over", what);
            continue;
        }
        kept_at[index] = (int32_t)collider_count++;
    }
    avatar->colliders = made_colliders;
    avatar->collider_count = collider_count;

    const json_value *groups = json_get(given, "colliderGroups");
    fx_import_collider_group *made_groups = KEEP_ZARRAY(context, fx_import_collider_group, groups->count + 1);
    for (uint32_t index = 0; index < groups->count; index++) {
        const json_value *group = json_at(groups, index);
        fx_import_collider_group *made = &made_groups[index];
        made->name = string_of(reading, json_get(group, "name"));
        const json_value *named = json_get(group, "colliders");
        uint32_t *members = KEEP_ARRAY(context, uint32_t, named->count + 1);
        for (uint32_t at = 0; at < named->count; at++) {
            uint32_t collider;
            if (json_uint(json_at(named, at), &collider) && collider < colliders->count && kept_at[collider] >= 0)
                members[made->collider_count++] = (uint32_t)kept_at[collider];
            else
                import_note(context, "the collider group %s names the collider %s, which is none", made->name, said_of(reading, json_at(named, at)));
        }
        made->colliders = members;
    }
    avatar->collider_groups = made_groups;
    avatar->collider_group_count = groups->count;

    uint8_t *swung = SCRATCH_ARRAY(context, uint8_t, reading->scene->node_count + 1);
    memset(swung, 0, reading->scene->node_count + 1);
    const json_value *springs = json_get(given, "springs");
    fx_import_spring *made_springs = KEEP_ZARRAY(context, fx_import_spring, springs->count + 1);
    for (uint32_t index = 0; index < springs->count; index++) {
        const json_value *spring = json_at(springs, index);
        fx_import_spring *made = &made_springs[index];
        made->name = string_of(reading, json_get(spring, "name"));
        const json_value *joints = json_get(spring, "joints");
        uint32_t *nodes = SCRATCH_ARRAY(context, uint32_t, joints->count + 1);
        const json_value **settings = SCRATCH_ARRAY(context, const json_value *, joints->count + 1);
        uint32_t node_count = 0;
        char what[96];
        snprintf(what, sizeof what, "a joint of the spring %s", made->name);
        for (uint32_t at = 0; at < joints->count; at++) {
            if (!spring_node(reading, what, json_get(json_at(joints, at), "node"), &nodes[node_count])) continue;
            settings[node_count++] = json_at(joints, at);
        }
        /* Each joint swings to the next: the last is the chain's tail. */
        fx_import_spring_joint *made_joints = KEEP_ARRAY(context, fx_import_spring_joint, node_count + 1);
        for (uint32_t at = 0; at + 1 < node_count; at++) {
            if (swung[nodes[at]]) {
                import_note(context, "the node %u swings in the spring %s and in one before it: the first keeps it", nodes[at], made->name);
                continue;
            }
            swung[nodes[at]] = 1;
            made_joints[made->joint_count++] = joint_one(nodes[at], (int32_t)nodes[at + 1], settings[at]);
        }
        if (made->joint_count == 0) import_note(context, "the spring %s has no joint to swing: it is passed over", made->name);
        made->joints = made_joints;
        made->collider_groups = groups_of(reading, made->name, json_get(spring, "colliderGroups"), &made->group_count);
        made->center = FX_IMPORT_NONE;
        uint32_t center;
        if (json_is(json_get(spring, "center")) && spring_node(reading, "the center of a spring", json_get(spring, "center"), &center))
            made->center = (int32_t)center;
    }
    avatar->springs = made_springs;
    avatar->spring_count = springs->count;
}

/* `node` and every node under it as joints, each before its children: each
 * swinging to its first child, or past its end for one with none. */
static void chain_zero(vrm_reading *reading, uint32_t node, const fx_import_spring_joint *settings, uint8_t *swung, list *made, const char *name)
{
    import_context *context = reading->context;
    const fx_import_scene *scene = reading->scene;
    list stack = { 0 };
    *LIST_PUSH(context->scratch, &stack, uint32_t) = node;
    while (stack.count > 0) {
        uint32_t at = LIST_AT(stack, uint32_t)[--stack.count];
        if (swung[at]) {
            import_note(context, "the node %u swings in the bone group %s and in one before it: the first keeps it", at, name);
            continue;
        }
        swung[at] = 1;
        const fx_import_node *held = &scene->nodes[at];
        fx_import_spring_joint joint = *settings;
        joint.node = at;
        joint.tail = held->child_count > 0 ? (int32_t)held->children[0] : FX_IMPORT_NONE;
        *LIST_PUSH(context->scratch, made, fx_import_spring_joint) = joint;
        /* The first child next, the others after it. */
        for (uint32_t child = held->child_count; child > 0; child--) *LIST_PUSH(context->scratch, &stack, uint32_t) = held->children[child - 1];
    }
}

/* 0.x's secondary animation: each collider group a node's balls, each bone
 * group's bones and every bone under them a spring's joints. */
static void springs_zero(vrm_reading *reading, const json_value *given)
{
    import_context *context = reading->context;
    fx_import_avatar *avatar = reading->avatar;
    if (!json_is(given)) return;
    const json_value *groups = json_get(given, "colliderGroups");
    list colliders = { 0 };
    fx_import_collider_group *made_groups = KEEP_ZARRAY(context, fx_import_collider_group, groups->count + 1);
    for (uint32_t index = 0; index < groups->count; index++) {
        const json_value *group = json_at(groups, index);
        char what[48];
        snprintf(what, sizeof what, "the collider group %u", index);
        uint32_t node;
        made_groups[index].name = "";
        const json_value *balls = json_get(group, "colliders");
        uint32_t *members = KEEP_ARRAY(context, uint32_t, balls->count + 1);
        made_groups[index].colliders = members;
        if (!spring_node(reading, what, json_get(group, "node"), &node)) continue;
        for (uint32_t at = 0; at < balls->count; at++) {
            const json_value *ball = json_at(balls, at);
            static const float origin[3] = { 0, 0, 0 };
            fx_import_collider collider;
            memset(&collider, 0, sizeof collider);
            collider.node = node;
            unity_vector(json_get(ball, "offset"), origin, collider.offset);
            collider.radius = maxf(0, finite_or(json_get(ball, "radius"), 0));
            members[made_groups[index].collider_count++] = colliders.count;
            *LIST_PUSH(context->scratch, &colliders, fx_import_collider) = collider;
        }
    }
    fx_import_collider *kept = KEEP_ARRAY(context, fx_import_collider, colliders.count + 1);
    if (colliders.count > 0) memcpy(kept, colliders.items, sizeof(fx_import_collider) * colliders.count);
    avatar->colliders = kept;
    avatar->collider_count = colliders.count;
    avatar->collider_groups = made_groups;
    avatar->collider_group_count = groups->count;

    uint8_t *swung = SCRATCH_ARRAY(context, uint8_t, reading->scene->node_count + 1);
    memset(swung, 0, reading->scene->node_count + 1);
    list springs = { 0 };
    const json_value *bone_groups = json_get(given, "boneGroups");
    for (uint32_t index = 0; index < bone_groups->count; index++) {
        const json_value *group = json_at(bone_groups, index);
        const char *name = string_of(reading, json_get(group, "comment"));
        static const float down[3] = { 0, -1, 0 };
        fx_import_spring_joint settings;
        memset(&settings, 0, sizeof settings);
        settings.hit_radius = maxf(0, finite_or(json_get(group, "hitRadius"), 0.02f));
        /* The file spells it so. */
        settings.stiffness = maxf(0, finite_or(json_get(group, "stiffiness"), 1));
        settings.gravity_power = maxf(0, finite_or(json_get(group, "gravityPower"), 0));
        unity_vector(json_get(group, "gravityDir"), down, settings.gravity_dir);
        settings.drag_force = clampf(finite_or(json_get(group, "dragForce"), 0.4f), 0, 1);
        int64_t center_at = -1;
        json_int(json_get(group, "center"), &center_at);
        int32_t center = FX_IMPORT_NONE;
        uint32_t center_node;
        if (center_at >= 0 && spring_node(reading, "the center of a bone group", json_get(group, "center"), &center_node)) center = (int32_t)center_node;
        uint32_t group_count;
        const uint32_t *collider_groups = groups_of(reading, name, json_get(group, "colliderGroups"), &group_count);
        const json_value *bones = json_get(group, "bones");
        for (uint32_t at = 0; at < bones->count; at++) {
            uint32_t root;
            if (!spring_node(reading, "a bone of a bone group", json_at(bones, at), &root)) continue;
            list joints = { 0 };
            chain_zero(reading, root, &settings, swung, &joints, name);
            fx_import_spring_joint *kept_joints = KEEP_ARRAY(context, fx_import_spring_joint, joints.count + 1);
            if (joints.count > 0) memcpy(kept_joints, joints.items, sizeof(fx_import_spring_joint) * joints.count);
            fx_import_spring spring = { name, joints.count, group_count, center, kept_joints, collider_groups };
            *LIST_PUSH(context->scratch, &springs, fx_import_spring) = spring;
        }
    }
    fx_import_spring *kept_springs = KEEP_ARRAY(context, fx_import_spring, springs.count + 1);
    if (springs.count > 0) memcpy(kept_springs, springs.items, sizeof(fx_import_spring) * springs.count);
    avatar->springs = kept_springs;
    avatar->spring_count = springs.count;
}

/* ------------------------------------------------------------ constraints */

static const char *const roll_axes[] = { "X", "Y", "Z" };
static const char *const aim_axes[] = { "PositiveX", "NegativeX", "PositiveY", "NegativeY", "PositiveZ", "NegativeZ" };

/* Whether constraint `later` has to be worked out after `first`: its source
 * or its own node is moved by what `first` moves. */
static bool depends_on(const fx_import_scene *scene, const fx_import_constraint *later, const fx_import_constraint *first)
{
    if (later->source == first->node || is_under(scene, later->source, first->node)) return true;
    return is_under(scene, later->node, first->node);
}

/* VRMC_node_constraint on each node, put in the order they are worked out
 * in: each after those it depends on. Those that depend on each other in a
 * ring are passed over. */
static void constraints_read(vrm_reading *reading)
{
    import_context *context = reading->context;
    const fx_import_scene *scene = reading->scene;
    const json_value *nodes = json_get(reading->document->root, "nodes");
    list made = { 0 };
    for (uint32_t node = 0; node < nodes->count; node++) {
        const json_value *given = json_get(json_get(json_get(json_at(nodes, node), "extensions"), "VRMC_node_constraint"), "constraint");
        if (!json_is(given)) continue;
        fx_import_constraint constraint;
        memset(&constraint, 0, sizeof constraint);
        constraint.node = node;
        const json_value *roll = json_get(given, "roll"), *aim = json_get(given, "aim"), *rotation = json_get(given, "rotation");
        const json_value *held = json_is(roll) ? roll : json_is(aim) ? aim : rotation;
        if (!json_is(held)) {
            import_note(context, "the node %u's constraint is none VRM 1.0 has: it is passed over", node);
            continue;
        }
        constraint.kind = json_is(roll) ? FX_CONSTRAINT_ROLL : json_is(aim) ? FX_CONSTRAINT_AIM : FX_CONSTRAINT_ROTATION;
        if (!json_uint(json_get(held, "source"), &constraint.source) || constraint.source >= scene->node_count || constraint.source == node) {
            import_note(context, "the node %u's constraint has no source the model has: it is passed over", node);
            continue;
        }
        if (constraint.kind == FX_CONSTRAINT_ROLL) {
            int32_t axis = SPELLED(json_string(json_get(held, "rollAxis"), ""), roll_axes);
            if (axis < 0) {
                import_note(context, "the node %u's roll is about no axis VRM 1.0 has: it is passed over", node);
                continue;
            }
            constraint.axis = (uint32_t)(axis * 2);
        } else if (constraint.kind == FX_CONSTRAINT_AIM) {
            int32_t axis = SPELLED(json_string(json_get(held, "aimAxis"), ""), aim_axes);
            if (axis < 0) {
                import_note(context, "the node %u's aim is along no axis VRM 1.0 has: it is passed over", node);
                continue;
            }
            constraint.axis = (uint32_t)axis;
        }
        constraint.weight = clampf(finite_or(json_get(held, "weight"), 1), 0, 1);
        *LIST_PUSH(context->scratch, &made, fx_import_constraint) = constraint;
    }
    const fx_import_constraint *items = LIST_AT(made, fx_import_constraint);
    fx_import_constraint *out = KEEP_ARRAY(context, fx_import_constraint, made.count + 1);
    uint8_t *placed = SCRATCH_ARRAY(context, uint8_t, made.count + 1);
    memset(placed, 0, made.count + 1);
    uint32_t count = 0;
    for (bool progress = true; progress;) {
        progress = false;
        for (uint32_t at = 0; at < made.count; at++) {
            if (placed[at]) continue;
            bool ready = true;
            for (uint32_t other = 0; other < made.count && ready; other++)
                if (other != at && !placed[other] && depends_on(scene, &items[at], &items[other])) ready = false;
            if (!ready) continue;
            out[count++] = items[at];
            placed[at] = 1;
            progress = true;
        }
    }
    for (uint32_t at = 0; at < made.count; at++)
        if (!placed[at]) import_note(context, "the node %u's constraint depends on itself through others: it is passed over", items[at].node);
    reading->avatar->constraints = out;
    reading->avatar->constraint_count = count;
}

/* ----------------------------------------------------------------- MToon */

static void decoded3(const float *color, float *out)
{
    for (uint32_t at = 0; at < 3; at++) out[at] = srgb_to_linear(maxf(color[at], 0));
}

static bool keyword_on(const json_value *keywords, const char *name) { return json_bool(json_get(keywords, name), false); }

/* How a 0.x's see-through layers are drawn among themselves: none, seen through, writing depth. */
enum { QUEUE_NONE, QUEUE_SEE_THROUGH, QUEUE_WRITES_DEPTH };

static int queue_kind(const json_value *given)
{
    if (!keyword_on(json_get(given, "keywordMap"), "_ALPHABLEND_ON")) return QUEUE_NONE;
    return finite_or(json_get(json_get(given, "floatProperties"), "_ZWrite"), 0) == 1 ? QUEUE_WRITES_DEPTH : QUEUE_SEE_THROUGH;
}

/* A 0.x's render queue as 1.0's offset: its place among the queues its
 * file's layers of its kind are drawn in, each once, counted to nought from
 * the last for one seen through, from nought for one that writes depth. */
static int32_t old_queue_offset(const json_value *all, const json_value *given)
{
    int kind = queue_kind(given);
    int64_t queue;
    if (kind == QUEUE_NONE || !json_int(json_get(given, "renderQueue"), &queue)) return 0;
    int32_t below = 0, count = 0;
    for (uint32_t at = 0; at < all->count; at++) {
        const json_value *other = json_at(all, at);
        int64_t held;
        if (queue_kind(other) != kind || !json_int(json_get(other, "renderQueue"), &held)) continue;
        bool seen = false;
        for (uint32_t earlier = 0; earlier < at && !seen; earlier++) {
            int64_t earlier_queue;
            seen = queue_kind(json_at(all, earlier)) == kind && json_int(json_get(json_at(all, earlier), "renderQueue"), &earlier_queue) && earlier_queue == held;
        }
        if (seen) continue;
        count++;
        if (held < queue) below++;
    }
    if (kind == QUEUE_SEE_THROUGH) return below - count + 1 < -QUEUE_REACH ? -QUEUE_REACH : below - count + 1 > 0 ? 0 : below - count + 1;
    return below > QUEUE_REACH ? QUEUE_REACH : below;
}

static fx_import_texture_ref old_texture(vrm_reading *reading, const json_value *pictures, const char *name)
{
    int32_t index = json_index(json_get(pictures, name));
    return index >= 0 ? gltf_texture_at(reading->document, index) : no_texture();
}

/* A 0.x's MToon, `given` among `all` its file's, as 1.0 says it. */
static void mtoon_zero(vrm_reading *reading, const json_value *all, const json_value *given, fx_import_mtoon *out)
{
    const json_value *floats = json_get(given, "floatProperties");
    const json_value *vectors = json_get(given, "vectorProperties");
    const json_value *pictures = json_get(given, "textureProperties");
    const json_value *keywords = json_get(given, "keywordMap");
    static const float white[4] = { 1, 1, 1, 1 }, black[4] = { 0, 0, 0, 0 }, shade[3] = { 0.97f, 0.81f, 0.86f };
    float held[4];
    out->version = 0;

    /* Its colours were kept as the screen shows them; the alpha as it is. */
    const json_value *color = json_get(vectors, "_Color");
    for (uint32_t at = 0; at < 4; at++) held[at] = color->count >= 4 ? finite_or(json_at(color, at), white[at]) : white[at];
    decoded3(held, out->base_color);
    out->base_color[3] = held[3];
    triple_of(json_get(vectors, "_ShadeColor"), shade, held);
    decoded3(held, out->shade_color);

    /* Its shift moved the edge and its toony hardened it, the two together. */
    float shift = finite_or(json_get(floats, "_ShadeShift"), 0);
    float toony = finite_or(json_get(floats, "_ShadeToony"), 0.9f);
    float blend = 0.5f + 0.5f * shift;
    out->shading_toony = toony + (1 - toony) * blend;
    out->shading_shift = -shift - (1 - out->shading_toony);
    out->shading_shift_texture_scale = 1;
    out->gi_equalization = clampf(1 - finite_or(json_get(floats, "_IndirectLightIntensity"), 0.1f), 0, 1);
    out->matcap_color[0] = out->matcap_color[1] = out->matcap_color[2] = 1;
    triple_of(json_get(vectors, "_RimColor"), black, held);
    decoded3(held, out->rim_color);
    out->rim_fresnel_power = finite_or(json_get(floats, "_RimFresnelPower"), 1);
    out->rim_lift = finite_or(json_get(floats, "_RimLift"), 0);
    out->rim_lighting_mix = finite_or(json_get(floats, "_RimLightingMix"), 0);

    int64_t mode = 0;
    json_int(json_get(floats, "_OutlineWidthMode"), &mode);
    out->outline_mode = mode == 1 ? FX_IMPORT_OUTLINE_WORLD : mode == 2 ? FX_IMPORT_OUTLINE_SCREEN : FX_IMPORT_OUTLINE_NONE;
    out->outline_width = CENTIMETRES * finite_or(json_get(floats, "_OutlineWidth"), 0);
    triple_of(json_get(vectors, "_OutlineColor"), black, held);
    decoded3(held, out->outline_color);
    /* Lit only where its colour was mixed with the light's. */
    int64_t color_mode = 0;
    json_int(json_get(floats, "_OutlineColorMode"), &color_mode);
    out->outline_lighting_mix = color_mode == 1 ? finite_or(json_get(floats, "_OutlineLightingMix"), 1) : 0;

    /* Its pictures moved up the other way. */
    out->uv_scroll[0] = finite_or(json_get(floats, "_UvAnimScrollX"), 0);
    out->uv_scroll[1] = -finite_or(json_get(floats, "_UvAnimScrollY"), 0);
    out->uv_rotation = finite_or(json_get(floats, "_UvAnimRotation"), 0);

    bool see_through = keyword_on(keywords, "_ALPHABLEND_ON");
    out->transparent_with_z_write = see_through && finite_or(json_get(floats, "_ZWrite"), 0) == 1;
    out->render_queue_offset = old_queue_offset(all, given);
    out->receive_shadow_rate = finite_or(json_get(floats, "_ReceiveShadowRate"), 1);
    out->light_color_attenuation = finite_or(json_get(floats, "_LightColorAttenuation"), 0);

    triple_of(json_get(vectors, "_EmissionColor"), black, held);
    decoded3(held, out->emissive);
    out->normal_scale = finite_or(json_get(floats, "_BumpScale"), 1);
    out->alpha_mode = see_through ? FX_IMPORT_ALPHA_BLEND : keyword_on(keywords, "_ALPHATEST_ON") ? FX_IMPORT_ALPHA_MASK : FX_IMPORT_ALPHA_OPAQUE;
    out->alpha_cutoff = finite_or(json_get(floats, "_Cutoff"), 0.5f);
    /* Unity's culling: off, front, back. */
    int64_t cull = 2;
    json_int(json_get(floats, "_CullMode"), &cull);
    out->double_sided = cull == 0;

    out->base_color_texture = old_texture(reading, pictures, "_MainTex");
    out->emissive_texture = old_texture(reading, pictures, "_EmissionMap");
    out->normal_texture = old_texture(reading, pictures, "_BumpMap");
    out->shade_multiply_texture = old_texture(reading, pictures, "_ShadeTexture");
    out->shading_shift_texture = old_texture(reading, pictures, "_ShadingGradeTexture");
    out->matcap_texture = old_texture(reading, pictures, "_SphereAdd");
    out->rim_multiply_texture = old_texture(reading, pictures, "_RimTexture");
    out->outline_width_texture = old_texture(reading, pictures, "_OutlineWidthTexture");
    out->uv_animation_mask_texture = old_texture(reading, pictures, "_UvAnimMaskTexture");
    /* Unity's offset and scale for every picture but the matcap, its rows from the bottom up. */
    static const float laid_default[4] = { 0, 0, 1, 1 };
    const json_value *laid_given = json_get(vectors, "_MainTex");
    float laid[4];
    for (uint32_t at = 0; at < 4; at++) laid[at] = laid_given->count >= 4 ? finite_or(json_at(laid_given, at), laid_default[at]) : laid_default[at];
    fx_import_texture_ref *moved[] = {
        &out->base_color_texture, &out->emissive_texture, &out->normal_texture, &out->shade_multiply_texture, &out->shading_shift_texture,
        &out->rim_multiply_texture, &out->outline_width_texture, &out->uv_animation_mask_texture,
    };
    for (size_t at = 0; at < sizeof moved / sizeof moved[0]; at++) {
        moved[at]->scale[0] = laid[2], moved[at]->scale[1] = laid[3];
        moved[at]->offset[0] = laid[0], moved[at]->offset[1] = 1 - laid[3] - laid[1];
    }
}

/* A 1.0's MToon: its extension, and what its glTF material says of the rest. */
static void mtoon_one(vrm_reading *reading, const json_value *given, const fx_import_material *material, fx_import_mtoon *out)
{
    const gltf_document *document = reading->document;
    static const float white[3] = { 1, 1, 1 }, black[3] = { 0, 0, 0 };
    out->version = 1;
    out->alpha_mode = material->alpha_mode;
    out->alpha_cutoff = material->alpha_cutoff;
    out->double_sided = material->double_sided;
    memcpy(out->base_color, material->base_color, sizeof out->base_color);
    out->base_color_texture = material->base_color_texture;
    for (uint32_t at = 0; at < 3; at++) out->emissive[at] = material->emissive[at] * material->emissive_strength;
    out->emissive_texture = material->emissive_texture;
    out->normal_scale = material->normal_scale;
    out->normal_texture = material->normal_texture;
    triple_of(json_get(given, "shadeColorFactor"), white, out->shade_color);
    out->shade_multiply_texture = gltf_texture_ref(document, json_get(given, "shadeMultiplyTexture"));
    out->shading_shift = finite_or(json_get(given, "shadingShiftFactor"), 0);
    out->shading_shift_texture = gltf_texture_ref(document, json_get(given, "shadingShiftTexture"));
    out->shading_shift_texture_scale = finite_or(json_get(json_get(given, "shadingShiftTexture"), "scale"), 1);
    out->shading_toony = finite_or(json_get(given, "shadingToonyFactor"), 0.9f);
    out->gi_equalization = finite_or(json_get(given, "giEqualizationFactor"), 0.9f);
    triple_of(json_get(given, "matcapFactor"), white, out->matcap_color);
    out->matcap_texture = gltf_texture_ref(document, json_get(given, "matcapTexture"));
    triple_of(json_get(given, "parametricRimColorFactor"), black, out->rim_color);
    out->rim_fresnel_power = finite_or(json_get(given, "parametricRimFresnelPowerFactor"), 5);
    out->rim_lift = finite_or(json_get(given, "parametricRimLiftFactor"), 0);
    out->rim_lighting_mix = finite_or(json_get(given, "rimLightingMixFactor"), 1);
    out->rim_multiply_texture = gltf_texture_ref(document, json_get(given, "rimMultiplyTexture"));
    const char *mode = json_string(json_get(given, "outlineWidthMode"), "");
    out->outline_mode = strcmp(mode, "worldCoordinates") == 0 ? FX_IMPORT_OUTLINE_WORLD : strcmp(mode, "screenCoordinates") == 0 ? FX_IMPORT_OUTLINE_SCREEN : FX_IMPORT_OUTLINE_NONE;
    out->outline_width = finite_or(json_get(given, "outlineWidthFactor"), 0);
    out->outline_width_texture = gltf_texture_ref(document, json_get(given, "outlineWidthMultiplyTexture"));
    triple_of(json_get(given, "outlineColorFactor"), black, out->outline_color);
    out->outline_lighting_mix = finite_or(json_get(given, "outlineLightingMixFactor"), 1);
    out->uv_animation_mask_texture = gltf_texture_ref(document, json_get(given, "uvAnimationMaskTexture"));
    out->uv_scroll[0] = finite_or(json_get(given, "uvAnimationScrollXSpeedFactor"), 0);
    out->uv_scroll[1] = finite_or(json_get(given, "uvAnimationScrollYSpeedFactor"), 0);
    out->uv_rotation = finite_or(json_get(given, "uvAnimationRotationSpeedFactor"), 0);
    out->transparent_with_z_write = json_bool(json_get(given, "transparentWithZWrite"), false);
    int64_t offset = 0;
    json_int(json_get(given, "renderQueueOffsetNumber"), &offset);
    out->render_queue_offset = (int32_t)(offset < -QUEUE_REACH ? -QUEUE_REACH : offset > QUEUE_REACH ? QUEUE_REACH : offset);
    out->receive_shadow_rate = 1;
    out->light_color_attenuation = 0;
}

/* Each material's MToon: a 1.0's from its own extension, a 0.x's from the
 * root's properties at its place among them where their shader is MToon.
 * A 0.x's pictures are laid on its glTF material where that names none,
 * so its normal maps are read as normals. */
static void materials_read(vrm_reading *reading)
{
    const json_value *materials = reading->document->materials;
    const json_value *old = json_get(json_get(json_get(reading->document->root, "extensions"), "VRM"), "materialProperties");
    fx_import_material *made = (fx_import_material *)reading->scene->materials;
    for (uint32_t at = 0; at < reading->scene->material_count; at++) {
        const json_value *one = json_get(json_get(json_at(materials, at), "extensions"), "VRMC_materials_mtoon");
        fx_import_mtoon *toon = NULL;
        if (json_is(one)) {
            toon = KEEP_ZARRAY(reading->context, fx_import_mtoon, 1);
            mtoon_one(reading, one, &made[at], toon);
        } else {
            const json_value *given = json_at(old, at);
            if (!json_text_is(json_get(given, "shader"), "VRM/MToon")) continue;
            toon = KEEP_ZARRAY(reading->context, fx_import_mtoon, 1);
            mtoon_zero(reading, old, given, toon);
            const json_value *pictures = json_get(given, "textureProperties");
            if (made[at].base_color_texture.image < 0) made[at].base_color_texture = old_texture(reading, pictures, "_MainTex");
            if (made[at].normal_texture.image < 0) made[at].normal_texture = old_texture(reading, pictures, "_BumpMap");
            if (made[at].emissive_texture.image < 0) made[at].emissive_texture = old_texture(reading, pictures, "_EmissionMap");
        }
        made[at].mtoon = toon;
        made[at].extensions |= FX_IMPORT_MATERIAL_MTOON;
    }
}

/* ------------------------------------------------------------------ .vrma */

static bool motion_node(vrm_reading *reading, const char *what, const json_value *given, uint32_t *out)
{
    if (!json_uint(json_get(given, "node"), out)) {
        import_note(reading->context, "%s is the node %s, which is none", what, said_of(reading, json_get(given, "node")));
        return false;
    }
    if (*out >= reading->scene->node_count) {
        import_note(reading->context, "%s is the node %u, and the file has %u", what, *out, reading->scene->node_count);
        return false;
    }
    return true;
}

static void motion_expression(vrm_reading *reading, list *made, const char *name, const json_value *given)
{
    uint32_t node;
    if (!motion_node(reading, name, given, &node)) return;
    const fx_import_expression_node *items = LIST_AT(*made, fx_import_expression_node);
    for (uint32_t at = 0; at < made->count; at++)
        if (strcmp(items[at].name, name) == 0) {
            import_note(reading->context, "the expression %s is given twice: the first is kept", name);
            return;
        }
    *LIST_PUSH(reading->context->scratch, made, fx_import_expression_node) = (fx_import_expression_node){ kept_text(reading, name), node };
}

/* What a .vrma's nodes stand for: a person's bones, an avatar's
 * expressions, and where it looks. */
static void motion_read(vrm_reading *reading, const json_value *given)
{
    import_context *context = reading->context;
    fx_import_motion *motion = KEEP_ZARRAY(context, fx_import_motion, 1);
    for (uint32_t bone = 0; bone < FX_HUMAN_BONE_COUNT; bone++) motion->human_bones[bone] = FX_IMPORT_NONE;
    motion->look_at = FX_IMPORT_NONE;
    motion->spec_version = string_of(reading, json_get(given, "specVersion"));
    if (strcmp(motion->spec_version, "1.0") != 0)
        import_note(context, "it says it follows the spec %s: it is read as 1.0", motion->spec_version[0] != 0 ? motion->spec_version : "of no version");
    const json_value *bones = json_get(json_get(given, "humanoid"), "humanBones");
    for (uint32_t at = 0; bones->kind == JSON_OBJECT && at < bones->count; at++) {
        const json_member *member = &bones->as.members[at];
        int32_t bone = human_bone_named(member->key);
        if (bone < 0) {
            import_note(context, "%s is not a bone VRM 1.0 has: it is passed over", member->key);
            continue;
        }
        if (bone == FX_HUMAN_LEFT_EYE || bone == FX_HUMAN_RIGHT_EYE) {
            import_note(context, "the bone %s is moved by where it looks, not by its own: it is passed over", member->key);
            continue;
        }
        uint32_t node;
        if (!motion_node(reading, member->key, &member->value, &node)) continue;
        if (motion->human_bones[bone] != FX_IMPORT_NONE) {
            import_note(context, "the bone %s is given twice: the first is kept", member->key);
            continue;
        }
        bool taken = false;
        for (uint32_t other = 0; other < FX_HUMAN_BONE_COUNT && !taken; other++)
            if (motion->human_bones[other] == (int32_t)node) {
                import_note(context, "the node %u is %s and %s: it is kept as %s", node, human_bone_names[other], member->key, human_bone_names[other]);
                taken = true;
            }
        if (!taken) motion->human_bones[bone] = (int32_t)node;
    }
    list made = { 0 };
    const json_value *expressions = json_get(given, "expressions");
    const json_value *presets = json_get(expressions, "preset");
    for (uint32_t at = 0; presets->kind == JSON_OBJECT && at < presets->count; at++) {
        const json_member *member = &presets->as.members[at];
        int32_t preset = preset_named(member->key);
        if (preset < 0) {
            import_note(context, "%s is not an expression VRM 1.0 has: it is passed over", member->key);
            continue;
        }
        if (preset >= FX_PRESET_LOOK_UP && preset <= FX_PRESET_LOOK_RIGHT) {
            import_note(context, "the expression %s is made by where it looks: it is passed over", member->key);
            continue;
        }
        motion_expression(reading, &made, preset_names[preset], &member->value);
    }
    const json_value *custom = json_get(expressions, "custom");
    for (uint32_t at = 0; custom->kind == JSON_OBJECT && at < custom->count; at++) {
        const json_member *member = &custom->as.members[at];
        if (preset_named(member->key) >= 0) {
            import_note(context, "the expression %s of its own is called as a preset is: it is passed over", member->key);
            continue;
        }
        motion_expression(reading, &made, member->key, &member->value);
    }
    fx_import_expression_node *kept = KEEP_ARRAY(context, fx_import_expression_node, made.count + 1);
    if (made.count > 0) memcpy(kept, made.items, sizeof(fx_import_expression_node) * made.count);
    motion->expressions = kept;
    motion->expression_count = made.count;
    const json_value *look_at = json_get(given, "lookAt");
    uint32_t look_node;
    if (json_is(json_get(look_at, "node")) && motion_node(reading, "the look", look_at, &look_node)) motion->look_at = (int32_t)look_node;
    const json_value *offset = json_get(look_at, "offsetFromHeadBone");
    if (offset->count == 3)
        for (uint32_t at = 0; at < 3; at++) motion->offset_from_head[at] = json_float(json_at(offset, at), 0);
    reading->scene->motion = motion;
}

/* ------------------------------------------------------------------- read */

void vrm_read(import_context *context, const gltf_document *document)
{
    fx_import_scene *scene = &context->scene->scene;
    vrm_reading reading = { context, document, scene, NULL };
    const json_value *extensions = json_get(document->root, "extensions");
    const json_value *one = json_get(extensions, "VRMC_vrm"), *zero = json_get(extensions, "VRM");
    const json_value *animation = json_get(extensions, "VRMC_vrm_animation");
    if (json_is(animation)) motion_read(&reading, animation);
    /* Each material's MToon, whether or not the file is an avatar. */
    materials_read(&reading);
    if (!json_is(one) && !json_is(zero)) return;

    fx_import_avatar *avatar = KEEP_ZARRAY(context, fx_import_avatar, 1);
    reading.avatar = avatar;
    context->scene->avatar = avatar;
    scene->avatar = avatar;
    for (uint32_t bone = 0; bone < FX_HUMAN_BONE_COUNT; bone++) avatar->human_bones[bone] = FX_IMPORT_NONE;
    avatar->exporter = "";
    avatar->look_at.offset[1] = LOOK_EYE_HEIGHT;
    fx_import_range_map unit = { LOOK_RANGE, LOOK_DEGREES };
    avatar->look_at.horizontal_inner = avatar->look_at.horizontal_outer = avatar->look_at.vertical_down = avatar->look_at.vertical_up = unit;
    if (json_is(one)) {
        avatar->version = 1;
        avatar->front[2] = 1;
        avatar->spec_version = string_of(&reading, json_get(one, "specVersion"));
        meta_one(&reading, json_get(one, "meta"));
        bones_one(&reading, json_get(json_get(one, "humanoid"), "humanBones"));
        expressions_one(&reading, json_get(one, "expressions"));
        look_at_one(&reading, json_get(one, "lookAt"));
        first_person_one(&reading, json_get(one, "firstPerson"));
        springs_one(&reading, json_get(extensions, "VRMC_springBone"));
        constraints_read(&reading);
    } else {
        avatar->version = 0;
        avatar->front[2] = -1;
        avatar->spec_version = string_of(&reading, json_get(zero, "specVersion"));
        avatar->exporter = string_of(&reading, json_get(zero, "exporterVersion"));
        meta_zero(&reading, json_get(zero, "meta"));
        bones_zero(&reading, json_get(json_get(zero, "humanoid"), "humanBones"));
        expressions_zero(&reading, json_get(json_get(zero, "blendShapeMaster"), "blendShapeGroups"));
        first_person_zero(&reading, json_get(zero, "firstPerson"));
        springs_zero(&reading, json_get(zero, "secondaryAnimation"));
    }
    if (avatar->expressions == NULL) avatar->expressions = KEEP_ZARRAY(context, fx_import_expression, 1);
    if (avatar->first_person == NULL) avatar->first_person = KEEP_ZARRAY(context, fx_import_mesh_annotation, 1);
    check_bones(&reading);
}
