/* SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef FLUXION_IMPORT_FBX_H
#define FLUXION_IMPORT_FBX_H

/* An FBX file as its tree of nodes, binary or ASCII alike: each node a name,
 * its properties and its children. What the scene is made from. */

#include "import_internal.h"

/* A property's kind, by the binary file's letters: a number, a string, raw
 * bytes, or an array. An ASCII file's whole numbers are 'L', the rest 'D',
 * its arrays 'd'. */
typedef struct fbx_property {
    char kind;
    uint32_t count;               /* an array's items; a string's or raw's bytes */
    union {
        int64_t integer;          /* Y C I L */
        double number;            /* F D */
        const char *text;         /* S: NUL-terminated, may hold NULs before it */
        const uint8_t *bytes;     /* R */
        const void *items;        /* f d l i b */
    } as;
} fbx_property;

typedef struct fbx_node {
    const char *name;
    uint32_t property_count;
    uint32_t child_count;
    const fbx_property *properties;
    const struct fbx_node *children;
} fbx_node;

/* The file's nodes under one root with no name, in scratch memory. Its
 * version is 7400 for 7.4. */
const fbx_node *fbx_parse(import_context *context, const uint8_t *bytes, size_t size, uint32_t *version);

const fbx_node *fbx_child(const fbx_node *node, const char *name);
const fbx_property *fbx_property_at(const fbx_node *node, uint32_t index);
double fbx_number(const fbx_property *property, double fallback);
int64_t fbx_integer(const fbx_property *property, int64_t fallback);
const char *fbx_text(const fbx_property *property, const char *fallback);

/* An array property as doubles, ints, or its count: each made from what
 * the file wrote it as, in scratch memory where it was another kind. */
const double *fbx_doubles(import_context *context, const fbx_property *property, uint32_t *count);
const int32_t *fbx_ints(import_context *context, const fbx_property *property, uint32_t *count);
const int64_t *fbx_longs(import_context *context, const fbx_property *property, uint32_t *count);
const float *fbx_floats(import_context *context, const fbx_property *property, uint32_t *count);

/* The first child called `name`'s first property as one: the way most of
 * an FBX's single values are written. */
const fbx_property *fbx_value(const fbx_node *node, const char *name);

#endif
