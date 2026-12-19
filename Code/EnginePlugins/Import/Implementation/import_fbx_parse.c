/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* An FBX file's nodes: the binary form - records of a name, typed
 * properties and children, its arrays deflated - and the ASCII form, which
 * writes the same tree as text. Both come out as one tree of fbx_node. */

#include "import_fbx.h"

enum {
    BINARY_MAGIC_LENGTH = 21,
    BINARY_HEADER = 27,
    BINARY_VERSION_AT = 23,
    /* From 7.5 a record's offsets and counts are eight bytes, not four. */
    WIDE_RECORDS_FROM = 7500,
    OLDEST_VERSION = 7000,
    ARRAY_HEADER = 12,
    ENCODING_DEFLATE = 1,
    MAX_DEPTH = 64,
    /* An array past this many bytes is a mistake, not a mesh. */
    ARRAY_LIMIT = 1024u * 1024u * 1024u
};

static void bad(import_context *context) { import_fail(context, FX_IMPORT_BAD_MODEL); }

static uint32_t u32_at(const uint8_t *at) { return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24; }
static uint64_t u64_at(const uint8_t *at) { return (uint64_t)u32_at(at) | (uint64_t)u32_at(at + 4) << 32; }

/* --------------------------------------------------------------- binary */

typedef struct binary_reader {
    import_context *context;
    const uint8_t *bytes;
    size_t size;
    bool wide;
} binary_reader;

static size_t element_size(char kind)
{
    switch (kind) {
    case 'f': case 'i': return 4;
    case 'd': case 'l': return 8;
    case 'b': return 1;
    default: return 0;
    }
}

/* One property at `*at`: moves past it. */
static void binary_property(binary_reader *reader, size_t *at, fbx_property *out)
{
    import_context *context = reader->context;
    const uint8_t *bytes = reader->bytes;
    if (*at >= reader->size) bad(context);
    char kind = (char)bytes[(*at)++];
    size_t left = reader->size - *at;
    out->kind = kind;
    out->count = 0;
    const uint8_t *from = bytes + *at;
    switch (kind) {
    case 'Y':
        if (left < 2) bad(context);
        out->as.integer = (int16_t)(from[0] | from[1] << 8);
        *at += 2;
        return;
    case 'C':
        if (left < 1) bad(context);
        out->as.integer = from[0] != 0;
        *at += 1;
        return;
    case 'I':
        if (left < 4) bad(context);
        out->as.integer = (int32_t)u32_at(from);
        *at += 4;
        return;
    case 'L':
        if (left < 8) bad(context);
        out->as.integer = (int64_t)u64_at(from);
        *at += 8;
        return;
    case 'F': {
        if (left < 4) bad(context);
        float value;
        memcpy(&value, from, 4);
        out->as.number = value;
        *at += 4;
        return;
    }
    case 'D':
        if (left < 8) bad(context);
        memcpy(&out->as.number, from, 8);
        *at += 8;
        return;
    case 'S':
    case 'R': {
        if (left < 4) bad(context);
        uint32_t length = u32_at(from);
        if (length > left - 4) bad(context);
        if (kind == 'S') {
            char *text = arena_text(context->scratch, (const char *)from + 4, length);
            if (text == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
            out->as.text = text;
        } else {
            out->as.bytes = from + 4;
        }
        out->count = length;
        *at += 4 + (size_t)length;
        return;
    }
    case 'f': case 'd': case 'l': case 'i': case 'b': {
        if (left < ARRAY_HEADER) bad(context);
        uint32_t count = u32_at(from), encoding = u32_at(from + 4), stored = u32_at(from + 8);
        size_t item = element_size(kind);
        uint64_t total = (uint64_t)count * item;
        if (stored > left - ARRAY_HEADER || total > ARRAY_LIMIT) bad(context);
        const uint8_t *data = from + ARRAY_HEADER;
        void *items = import_scratch(context, total > 0 ? (size_t)total : 1);
        if (encoding == ENCODING_DEFLATE) {
            if (!inflate_zlib(data, stored, items, (size_t)total)) bad(context);
        } else {
            if (stored != total) bad(context);
            memcpy(items, data, (size_t)total);
        }
        out->as.items = items;
        out->count = count;
        *at += ARRAY_HEADER + (size_t)stored;
        return;
    }
    default: bad(context);
    }
}

static void binary_children(binary_reader *reader, size_t *at, size_t end, fbx_node *parent, uint32_t depth);

/* One record at `*at`, or false for the empty record that ends a list. */
static bool binary_node(binary_reader *reader, size_t *at, fbx_node *out, uint32_t depth)
{
    import_context *context = reader->context;
    size_t header = reader->wide ? 25 : 13;
    if (reader->size - *at < header) bad(context);
    const uint8_t *from = reader->bytes + *at;
    uint64_t end = reader->wide ? u64_at(from) : u32_at(from);
    uint64_t property_count = reader->wide ? u64_at(from + 8) : u32_at(from + 4);
    uint64_t property_bytes = reader->wide ? u64_at(from + 16) : u32_at(from + 8);
    uint8_t name_length = from[header - 1];
    if (end == 0) {
        *at += header;
        return false;
    }
    if (end > reader->size || end < *at + header + name_length || property_count > reader->size || depth > MAX_DEPTH) bad(context);
    char *name = arena_text(context->scratch, (const char *)from + header, name_length);
    if (name == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    out->name = name;
    *at += header + name_length;
    size_t properties_end = *at + (size_t)property_bytes;
    if (properties_end > end) bad(context);
    fbx_property *properties = SCRATCH_ARRAY(context, fbx_property, property_count + 1);
    for (uint64_t index = 0; index < property_count; index++) binary_property(reader, at, &properties[index]);
    if (*at != properties_end) bad(context);
    out->properties = properties;
    out->property_count = (uint32_t)property_count;
    out->child_count = 0;
    out->children = NULL;
    if (*at < end) binary_children(reader, at, (size_t)end, out, depth + 1);
    *at = (size_t)end;
    return true;
}

static void binary_children(binary_reader *reader, size_t *at, size_t end, fbx_node *parent, uint32_t depth)
{
    list children = { 0 };
    while (*at < end) {
        fbx_node child;
        if (!binary_node(reader, at, &child, depth)) break;
        *LIST_PUSH(reader->context->scratch, &children, fbx_node) = child;
    }
    parent->children = LIST_AT(children, fbx_node);
    parent->child_count = children.count;
}

static const fbx_node *binary_parse(import_context *context, const uint8_t *bytes, size_t size, uint32_t *version)
{
    if (size < BINARY_HEADER) bad(context);
    *version = u32_at(bytes + BINARY_VERSION_AT);
    if (*version < OLDEST_VERSION) import_fail(context, FX_IMPORT_UNSUPPORTED_MODEL);
    binary_reader reader = { context, bytes, size, *version >= WIDE_RECORDS_FROM };
    fbx_node *root = SCRATCH_ARRAY(context, fbx_node, 1);
    memset(root, 0, sizeof *root);
    root->name = "";
    size_t at = BINARY_HEADER;
    binary_children(&reader, &at, size, root, 0);
    return root;
}

/* ---------------------------------------------------------------- ASCII */

typedef struct text_reader {
    import_context *context;
    const char *at;
    const char *end;
} text_reader;

/* Past spaces and comments; across lines only where `lines` says. */
static void skip_blank(text_reader *reader, bool lines)
{
    while (reader->at < reader->end) {
        char held = *reader->at;
        if (held == ' ' || held == '\t' || held == '\r' || (lines && held == '\n')) {
            reader->at++;
        } else if (held == ';') {
            while (reader->at < reader->end && *reader->at != '\n') reader->at++;
        } else {
            return;
        }
    }
}

static bool name_character(char held)
{
    return (held >= 'a' && held <= 'z') || (held >= 'A' && held <= 'Z') || (held >= '0' && held <= '9') || held == '_' || held == '|' || held == '-' || held == '.';
}

/* A quoted string: &quot; made a quote. */
static const char *text_string(text_reader *reader, uint32_t *length)
{
    reader->at++;
    const char *start = reader->at;
    while (reader->at < reader->end && *reader->at != '"') reader->at++;
    if (reader->at >= reader->end) bad(reader->context);
    size_t given = (size_t)(reader->at - start);
    reader->at++;
    char *out = import_scratch(reader->context, given + 1);
    size_t written = 0;
    for (size_t at = 0; at < given; at++) {
        if (start[at] == '&' && given - at >= 6 && memcmp(start + at, "&quot;", 6) == 0) {
            out[written++] = '"';
            at += 5;
        } else {
            out[written++] = start[at];
        }
    }
    out[written] = 0;
    *length = (uint32_t)written;
    return out;
}

/* `*N { a: n,n,n }`: N numbers, kept as doubles. */
static void text_array(text_reader *reader, fbx_property *out)
{
    import_context *context = reader->context;
    reader->at++;
    double declared = 0;
    if (!text_number(&reader->at, reader->end, &declared) || declared < 0 || declared * sizeof(double) > ARRAY_LIMIT) bad(context);
    uint32_t count = (uint32_t)declared;
    skip_blank(reader, true);
    if (reader->at >= reader->end || *reader->at != '{') bad(context);
    reader->at++;
    skip_blank(reader, true);
    if (reader->end - reader->at >= 2 && reader->at[0] == 'a' && reader->at[1] == ':') reader->at += 2;
    double *items = SCRATCH_ARRAY(context, double, count + 1);
    uint32_t read = 0;
    for (;;) {
        skip_blank(reader, true);
        if (reader->at >= reader->end) bad(context);
        if (*reader->at == '}') {
            reader->at++;
            break;
        }
        if (*reader->at == ',') {
            reader->at++;
            continue;
        }
        double value;
        if (!text_number(&reader->at, reader->end, &value)) bad(context);
        if (read < count) items[read] = value;
        read++;
    }
    if (read != count) bad(context);
    out->kind = 'd';
    out->count = count;
    out->as.items = items;
}

/* One property: a number, a string, a bare word, or an array. */
static void text_property(text_reader *reader, fbx_property *out)
{
    import_context *context = reader->context;
    char held = *reader->at;
    memset(out, 0, sizeof *out);
    if (held == '"') {
        out->kind = 'S';
        out->as.text = text_string(reader, &out->count);
        return;
    }
    if (held == '*') {
        text_array(reader, out);
        return;
    }
    if ((held >= '0' && held <= '9') || held == '-' || held == '+' || held == '.') {
        const char *start = reader->at;
        if (held == '+') reader->at++;
        double value;
        if (!text_number(&reader->at, reader->end, &value)) bad(context);
        bool whole = true;
        for (const char *at = start; at < reader->at; at++)
            if (*at == '.' || *at == 'e' || *at == 'E') whole = false;
        if (whole && value >= -9.2e18 && value <= 9.2e18) {
            /* Whole numbers exactly, past what a double holds: ids are 64 bits. */
            int64_t integer = 0;
            const char *at = start;
            bool negative = *at == '-';
            if (*at == '-' || *at == '+') at++;
            for (; at < reader->at; at++) integer = integer * 10 + (*at - '0');
            out->kind = 'L';
            out->as.integer = negative ? -integer : integer;
        } else {
            out->kind = 'D';
            out->as.number = value;
        }
        return;
    }
    /* A bare word: T, Y, W... kept as a string. */
    const char *start = reader->at;
    while (reader->at < reader->end && name_character(*reader->at)) reader->at++;
    if (reader->at == start) bad(context);
    out->kind = 'S';
    out->count = (uint32_t)(reader->at - start);
    char *text = arena_text(context->scratch, start, out->count);
    if (text == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    out->as.text = text;
}

static void text_children(text_reader *reader, fbx_node *parent, uint32_t depth, bool braced);

/* `Name: properties { children }`. */
static void text_node(text_reader *reader, fbx_node *out, uint32_t depth)
{
    import_context *context = reader->context;
    const char *start = reader->at;
    while (reader->at < reader->end && name_character(*reader->at)) reader->at++;
    if (reader->at == start || reader->at >= reader->end || *reader->at != ':' || depth > MAX_DEPTH) bad(context);
    char *name = arena_text(context->scratch, start, (size_t)(reader->at - start));
    if (name == NULL) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    out->name = name;
    reader->at++;
    list properties = { 0 };
    bool more = true;
    while (more) {
        skip_blank(reader, false);
        if (reader->at >= reader->end || *reader->at == '\n' || *reader->at == '{' || *reader->at == '}') break;
        if (*reader->at == ',') {
            /* A property list may start with a comma, and goes on past the line after one. */
            reader->at++;
            skip_blank(reader, true);
            continue;
        }
        text_property(reader, LIST_PUSH(context->scratch, &properties, fbx_property));
        skip_blank(reader, false);
        more = reader->at < reader->end && *reader->at == ',';
        if (more) {
            reader->at++;
            skip_blank(reader, true);
        }
    }
    out->properties = LIST_AT(properties, fbx_property);
    out->property_count = properties.count;
    out->children = NULL;
    out->child_count = 0;
    skip_blank(reader, false);
    if (reader->at < reader->end && *reader->at == '{') {
        reader->at++;
        text_children(reader, out, depth + 1, true);
    }
}

static void text_children(text_reader *reader, fbx_node *parent, uint32_t depth, bool braced)
{
    list children = { 0 };
    for (;;) {
        skip_blank(reader, true);
        if (reader->at >= reader->end) {
            if (braced) bad(reader->context);
            break;
        }
        if (*reader->at == '}') {
            if (!braced) bad(reader->context);
            reader->at++;
            break;
        }
        text_node(reader, LIST_PUSH(reader->context->scratch, &children, fbx_node), depth);
    }
    parent->children = LIST_AT(children, fbx_node);
    parent->child_count = children.count;
}

static const fbx_node *text_parse(import_context *context, const uint8_t *bytes, size_t size, uint32_t *version)
{
    text_reader reader = { context, (const char *)bytes, (const char *)bytes + size };
    if (size >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) reader.at += 3;
    fbx_node *root = SCRATCH_ARRAY(context, fbx_node, 1);
    memset(root, 0, sizeof *root);
    root->name = "";
    text_children(&reader, root, 0, false);
    *version = (uint32_t)fbx_integer(fbx_value(fbx_child(root, "FBXHeaderExtension"), "FBXVersion"), 0);
    if (*version == 0) {
        /* "; FBX 7.4.0 project file" */
        const char *header = strstr((const char *)bytes, "FBX ");
        if (header != NULL && header - (const char *)bytes < 64 && header[4] >= '0' && header[4] <= '9')
            *version = (uint32_t)(header[4] - '0') * 1000 + (header[6] >= '0' && header[6] <= '9' ? (uint32_t)(header[6] - '0') * 100 : 0);
    }
    if (*version < OLDEST_VERSION) import_fail(context, FX_IMPORT_UNSUPPORTED_MODEL);
    return root;
}

const fbx_node *fbx_parse(import_context *context, const uint8_t *bytes, size_t size, uint32_t *version)
{
    static const char magic[] = "Kaydara FBX Binary  ";
    if (size >= BINARY_MAGIC_LENGTH && memcmp(bytes, magic, sizeof magic - 1) == 0) return binary_parse(context, bytes, size, version);
    return text_parse(context, bytes, size, version);
}

/* ------------------------------------------------------------- reading it */

const fbx_node *fbx_child(const fbx_node *node, const char *name)
{
    if (node == NULL) return NULL;
    for (uint32_t at = 0; at < node->child_count; at++)
        if (strcmp(node->children[at].name, name) == 0) return &node->children[at];
    return NULL;
}

const fbx_property *fbx_property_at(const fbx_node *node, uint32_t index)
{
    return node != NULL && index < node->property_count ? &node->properties[index] : NULL;
}

const fbx_property *fbx_value(const fbx_node *node, const char *name) { return fbx_property_at(fbx_child(node, name), 0); }

double fbx_number(const fbx_property *property, double fallback)
{
    if (property == NULL) return fallback;
    switch (property->kind) {
    case 'Y': case 'C': case 'I': case 'L': return (double)property->as.integer;
    case 'F': case 'D': return property->as.number;
    default: return fallback;
    }
}

int64_t fbx_integer(const fbx_property *property, int64_t fallback)
{
    if (property == NULL) return fallback;
    switch (property->kind) {
    case 'Y': case 'C': case 'I': case 'L': return property->as.integer;
    case 'F': case 'D': return (int64_t)property->as.number;
    /* An ASCII file's T, Y and N. */
    case 'S': return property->count == 1 ? (property->as.text[0] == 'T' || property->as.text[0] == 'Y' ? 1 : property->as.text[0] == 'N' || property->as.text[0] == 'F' ? 0 : fallback) : fallback;
    default: return fallback;
    }
}

const char *fbx_text(const fbx_property *property, const char *fallback)
{
    return property != NULL && property->kind == 'S' ? property->as.text : fallback;
}

/* Each array item as the kind wanted, whatever the file wrote. */
#define CONVERTED(type, wanted_kind, context, property, count)                                                     \
    do {                                                                                                         \
        *(count) = 0;                                                                                            \
        if ((property) == NULL) return NULL;                                                                     \
        char kind_ = (property)->kind;                                                                           \
        if (kind_ == (wanted_kind)) {                                                                            \
            *(count) = (property)->count;                                                                        \
            return (const type *)(property)->as.items;                                                           \
        }                                                                                                        \
        if (kind_ != 'f' && kind_ != 'd' && kind_ != 'l' && kind_ != 'i' && kind_ != 'b') return NULL;          \
        uint32_t items_ = (property)->count;                                                                     \
        type *out_ = SCRATCH_ARRAY((context), type, items_ + 1);                                                 \
        const void *from_ = (property)->as.items;                                                                \
        for (uint32_t at_ = 0; at_ < items_; at_++) {                                                            \
            switch (kind_) {                                                                                     \
            case 'f': { float value_; memcpy(&value_, (const float *)from_ + at_, sizeof value_); out_[at_] = (type)value_; break; } \
            case 'd': { double value_; memcpy(&value_, (const double *)from_ + at_, sizeof value_); out_[at_] = (type)value_; break; } \
            case 'l': { int64_t value_; memcpy(&value_, (const int64_t *)from_ + at_, sizeof value_); out_[at_] = (type)value_; break; } \
            case 'i': { int32_t value_; memcpy(&value_, (const int32_t *)from_ + at_, sizeof value_); out_[at_] = (type)value_; break; } \
            default: out_[at_] = (type)((const uint8_t *)from_)[at_]; break;                                     \
            }                                                                                                    \
        }                                                                                                        \
        *(count) = items_;                                                                                       \
        return out_;                                                                                             \
    } while (0)

const double *fbx_doubles(import_context *context, const fbx_property *property, uint32_t *count) { CONVERTED(double, 'd', context, property, count); }
const int32_t *fbx_ints(import_context *context, const fbx_property *property, uint32_t *count) { CONVERTED(int32_t, 'i', context, property, count); }
const int64_t *fbx_longs(import_context *context, const fbx_property *property, uint32_t *count) { CONVERTED(int64_t, 'l', context, property, count); }
const float *fbx_floats(import_context *context, const fbx_property *property, uint32_t *count) { CONVERTED(float, 'f', context, property, count); }
