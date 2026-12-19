/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* A JSON document read whole into an arena: what glTF's and VRM's readers
 * walk by key and index. Strings are unescaped and copied; numbers are
 * doubles, exact where the text has fifteen digits or fewer and a small
 * exponent, within an ulp up to nineteen - every number a glTF writer
 * writes - and read by strtod past that. */

#include <stdio.h>

#include "import_internal.h"

enum { MAX_DEPTH = 512, MAX_NEAR_DIGITS = 19, MAX_EXACT_EXPONENT = 22, NUMBER_TEXT = 64 };

const json_value json_null_value = { JSON_NULL, 0, { 0 }, NULL, 0 };

typedef struct parser {
    const char *at;
    const char *end;
    arena *memory;
    list values;
    list members;
    int depth;
} parser;

static bool parse_value(parser *reading, json_value *out);

static void skip_space(parser *reading)
{
    while (reading->at < reading->end) {
        char next = *reading->at;
        if (next != ' ' && next != '\t' && next != '\n' && next != '\r') return;
        reading->at++;
    }
}

static int hex_digit(char digit)
{
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
    return -1;
}

static bool read_hex4(const char *from, uint32_t *out)
{
    uint32_t value = 0;
    for (int digit = 0; digit < 4; digit++) {
        int held = hex_digit(from[digit]);
        if (held < 0) return false;
        value = value << 4 | (uint32_t)held;
    }
    *out = value;
    return true;
}

static uint32_t put_utf8(char *into, uint32_t code)
{
    if (code < 0x80) {
        into[0] = (char)code;
        return 1;
    }
    if (code < 0x800) {
        into[0] = (char)(0xC0 | code >> 6);
        into[1] = (char)(0x80 | (code & 0x3F));
        return 2;
    }
    if (code < 0x10000) {
        into[0] = (char)(0xE0 | code >> 12);
        into[1] = (char)(0x80 | (code >> 6 & 0x3F));
        into[2] = (char)(0x80 | (code & 0x3F));
        return 3;
    }
    into[0] = (char)(0xF0 | code >> 18);
    into[1] = (char)(0x80 | (code >> 12 & 0x3F));
    into[2] = (char)(0x80 | (code >> 6 & 0x3F));
    into[3] = (char)(0x80 | (code & 0x3F));
    return 4;
}

/* The string from just after its opening quote, unescaped into the arena. */
static bool parse_string(parser *reading, const char **text, uint32_t *length)
{
    const char *start = reading->at;
    bool escaped = false;
    while (reading->at < reading->end && *reading->at != '"') {
        if (*reading->at == '\\') {
            escaped = true;
            reading->at++;
        }
        reading->at++;
    }
    if (reading->at >= reading->end) return false;
    size_t span = (size_t)(reading->at - start);
    reading->at++;
    if (!escaped) {
        *text = arena_text(reading->memory, start, span);
        *length = (uint32_t)span;
        return *text != NULL;
    }
    /* Escapes never make a string longer. */
    char *out = arena_alloc(reading->memory, span + 1);
    if (out == NULL) return false;
    uint32_t written = 0;
    for (const char *from = start; from < start + span; from++) {
        if (*from != '\\') {
            out[written++] = *from;
            continue;
        }
        from++;
        switch (*from) {
        case 'n': out[written++] = '\n'; break;
        case 't': out[written++] = '\t'; break;
        case 'r': out[written++] = '\r'; break;
        case 'b': out[written++] = '\b'; break;
        case 'f': out[written++] = '\f'; break;
        case 'u': {
            uint32_t code;
            if (from + 4 >= start + span + 1 || !read_hex4(from + 1, &code)) return false;
            from += 4;
            /* A surrogate pair is one character. */
            uint32_t low;
            if (code >= 0xD800 && code < 0xDC00 && from + 6 < start + span + 1 && from[1] == '\\' && from[2] == 'u' &&
                read_hex4(from + 3, &low) && low >= 0xDC00 && low < 0xE000) {
                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                from += 6;
            }
            written += put_utf8(out + written, code);
            break;
        }
        default: out[written++] = *from; break;
        }
    }
    out[written] = 0;
    *text = out;
    *length = written;
    return true;
}

static const double exact_powers[MAX_EXACT_EXPONENT + 1] = {
    1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
};

bool text_number(const char **cursor, const char *end, double *out)
{
    const char *start = *cursor;
    const char *at = start;
    bool negative = false;
    if (at < end && *at == '-') {
        negative = true;
        at++;
    }
    uint64_t mantissa = 0;
    int digits = 0;
    int exponent = 0;
    bool any = false;
    while (at < end && *at >= '0' && *at <= '9') {
        if (digits < 19) {
            mantissa = mantissa * 10 + (uint64_t)(*at - '0');
            if (mantissa != 0) digits++;
        } else {
            exponent++;
        }
        at++;
        any = true;
    }
    if (at < end && *at == '.') {
        at++;
        while (at < end && *at >= '0' && *at <= '9') {
            if (digits < 19) {
                mantissa = mantissa * 10 + (uint64_t)(*at - '0');
                if (mantissa != 0) digits++;
                exponent--;
            }
            at++;
            any = true;
        }
    }
    if (!any) return false;
    if (at < end && (*at == 'e' || *at == 'E')) {
        at++;
        int sign = 1;
        if (at < end && (*at == '+' || *at == '-')) {
            if (*at == '-') sign = -1;
            at++;
        }
        int written = 0;
        bool exponent_digits = false;
        while (at < end && *at >= '0' && *at <= '9') {
            if (written < 10000) written = written * 10 + (*at - '0');
            at++;
            exponent_digits = true;
        }
        if (!exponent_digits) return false;
        exponent += sign * written;
    }
    /* Fifteen digits or fewer are exact; up to nineteen, as Blender writes
     * them, within an ulp - far finer than the floats they become. */
    if (digits <= MAX_NEAR_DIGITS && exponent >= -MAX_EXACT_EXPONENT && exponent <= MAX_EXACT_EXPONENT) {
        double value = (double)mantissa;
        value = exponent >= 0 ? value * exact_powers[exponent] : value / exact_powers[-exponent];
        *out = negative ? -value : value;
        *cursor = at;
        return true;
    }
    char text[NUMBER_TEXT];
    size_t length = (size_t)(at - start);
    if (length >= sizeof text) length = sizeof text - 1;
    memcpy(text, start, length);
    text[length] = 0;
    *out = strtod(text, NULL);
    *cursor = at;
    return true;
}

static bool parse_number(parser *reading, double *out) { return text_number(&reading->at, reading->end, out); }

static bool literal(parser *reading, const char *word, size_t length)
{
    if ((size_t)(reading->end - reading->at) < length || memcmp(reading->at, word, length) != 0) return false;
    reading->at += length;
    return true;
}

static bool parse_array(parser *reading, json_value *out)
{
    uint32_t base = reading->values.count;
    skip_space(reading);
    if (reading->at < reading->end && *reading->at == ']') {
        reading->at++;
    } else {
        for (;;) {
            json_value item;
            if (!parse_value(reading, &item)) return false;
            json_value *slot = LIST_PUSH(reading->memory, &reading->values, json_value);
            if (slot == NULL) return false;
            *slot = item;
            skip_space(reading);
            if (reading->at >= reading->end) return false;
            char next = *reading->at++;
            if (next == ']') break;
            if (next != ',') return false;
        }
    }
    uint32_t count = reading->values.count - base;
    out->kind = JSON_ARRAY;
    out->count = count;
    out->as.items = ARENA_ARRAY(reading->memory, json_value, count);
    if (out->as.items == NULL) return false;
    if (count > 0) memcpy(out->as.items, LIST_AT(reading->values, json_value) + base, sizeof(json_value) * count);
    reading->values.count = base;
    return true;
}

static bool parse_object(parser *reading, json_value *out)
{
    uint32_t base = reading->members.count;
    skip_space(reading);
    if (reading->at < reading->end && *reading->at == '}') {
        reading->at++;
    } else {
        for (;;) {
            skip_space(reading);
            if (reading->at >= reading->end || *reading->at != '"') return false;
            reading->at++;
            json_member member;
            if (!parse_string(reading, &member.key, &member.key_length)) return false;
            skip_space(reading);
            if (reading->at >= reading->end || *reading->at++ != ':') return false;
            if (!parse_value(reading, &member.value)) return false;
            json_member *slot = LIST_PUSH(reading->memory, &reading->members, json_member);
            if (slot == NULL) return false;
            *slot = member;
            skip_space(reading);
            if (reading->at >= reading->end) return false;
            char next = *reading->at++;
            if (next == '}') break;
            if (next != ',') return false;
        }
    }
    uint32_t count = reading->members.count - base;
    out->kind = JSON_OBJECT;
    out->count = count;
    out->as.members = ARENA_ARRAY(reading->memory, json_member, count);
    if (out->as.members == NULL) return false;
    if (count > 0) memcpy(out->as.members, LIST_AT(reading->members, json_member) + base, sizeof(json_member) * count);
    reading->members.count = base;
    return true;
}

static bool parse_value(parser *reading, json_value *out)
{
    skip_space(reading);
    if (reading->at >= reading->end) return false;
    memset(out, 0, sizeof *out);
    out->source = reading->at;
    bool done;
    char first = *reading->at;
    if (first == '{' || first == '[') {
        if (++reading->depth > MAX_DEPTH) return false;
        reading->at++;
        done = first == '{' ? parse_object(reading, out) : parse_array(reading, out);
        reading->depth--;
    } else if (first == '"') {
        reading->at++;
        out->kind = JSON_STRING;
        done = parse_string(reading, &out->as.text, &out->count);
    } else if (first == 't') {
        out->kind = JSON_TRUE;
        done = literal(reading, "true", 4);
    } else if (first == 'f') {
        out->kind = JSON_FALSE;
        done = literal(reading, "false", 5);
    } else if (first == 'n') {
        out->kind = JSON_NULL;
        done = literal(reading, "null", 4);
    } else {
        out->kind = JSON_NUMBER;
        done = parse_number(reading, &out->as.number);
    }
    out->source_length = (uint32_t)(reading->at - out->source);
    return done;
}

json_value *json_parse(arena *memory, const char *text, size_t length)
{
    parser reading = { text, text + length, memory, { 0 }, { 0 }, 0 };
    if (length >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) reading.at += 3;
    json_value *out = ARENA_ARRAY(memory, json_value, 1);
    if (out == NULL || !parse_value(&reading, out)) return NULL;
    skip_space(&reading);
    /* What a GLB pads its document with is space; anything else is not JSON. */
    while (reading.at < reading.end && *reading.at == 0) reading.at++;
    return reading.at == reading.end ? out : NULL;
}

const json_value *json_get(const json_value *object, const char *key)
{
    if (object->kind != JSON_OBJECT) return &json_null_value;
    size_t length = strlen(key);
    for (uint32_t at = 0; at < object->count; at++) {
        const json_member *member = &object->as.members[at];
        if (member->key_length == length && memcmp(member->key, key, length) == 0) return &member->value;
    }
    return &json_null_value;
}

const json_value *json_at(const json_value *array, uint32_t index)
{
    if (array->kind != JSON_ARRAY || index >= array->count) return &json_null_value;
    return &array->as.items[index];
}

float json_float(const json_value *value, float fallback)
{
    if (value->kind != JSON_NUMBER) return fallback;
    float out = (float)value->as.number;
    return isfinite(out) ? out : fallback;
}

bool json_int(const json_value *value, int64_t *out)
{
    if (value->kind != JSON_NUMBER) return false;
    double number = value->as.number;
    if (number != floor(number) || number < -9.2e18 || number > 9.2e18) return false;
    *out = (int64_t)number;
    return true;
}

bool json_uint(const json_value *value, uint32_t *out)
{
    int64_t held;
    if (!json_int(value, &held) || held < 0 || held > UINT32_MAX) return false;
    *out = (uint32_t)held;
    return true;
}

int32_t json_index(const json_value *value)
{
    int64_t held;
    if (!json_int(value, &held) || held < 0 || held > INT32_MAX) return FX_IMPORT_NONE;
    return (int32_t)held;
}

const char *json_string(const json_value *value, const char *fallback)
{
    return value->kind == JSON_STRING ? value->as.text : fallback;
}

bool json_bool(const json_value *value, bool fallback)
{
    if (value->kind == JSON_TRUE) return true;
    if (value->kind == JSON_FALSE) return false;
    return fallback;
}

bool json_text_is(const json_value *value, const char *text)
{
    return value->kind == JSON_STRING && strcmp(value->as.text, text) == 0;
}

void json_floats(const json_value *value, float *out, uint32_t count)
{
    if (value->kind != JSON_ARRAY) return;
    for (uint32_t at = 0; at < count && at < value->count; at++) out[at] = json_float(&value->as.items[at], out[at]);
}
