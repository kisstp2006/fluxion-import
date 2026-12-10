/* SPDX-License-Identifier: BSD-2-Clause */

/* A picture decoded, halved until it fits the size asked, given its mips
 * and compressed by what the materials show it as: BC7 for colour (sRGB)
 * and for data, BC5 for a normal map, BC6H for light past one. Colour is
 * averaged in linear light, a normal map's normals made one long again.
 * A DDS picture is compressed already: its blocks and mips are kept. */

#include "fluxion_image.h"
#include "import_internal.h"

/* Linear light back to sRGB through a table this fine. */
#define SRGB_STEPS 4096u

/* sRGB both ways: each byte as linear light, and linear light, in
 * SRGB_STEPS steps, as a byte. */
typedef struct srgb_tables {
    float linear[256];
    uint8_t encoded[SRGB_STEPS + 1];
} srgb_tables;

static void make_tables(srgb_tables *tables)
{
    for (uint32_t value = 0; value < 256; value++) tables->linear[value] = srgb_to_linear((float)value / 255.0f);
    for (uint32_t step = 0; step <= SRGB_STEPS; step++) {
        float linear = (float)step / SRGB_STEPS;
        float value = linear <= 0.0031308f ? linear * 12.92f : 1.055f * powf(linear, 1.0f / 2.4f) - 0.055f;
        tables->encoded[step] = (uint8_t)(clampf(value, 0, 1) * 255.0f + 0.5f);
    }
}

static uint8_t srgb_byte(const srgb_tables *tables, float linear) { return tables->encoded[(uint32_t)(clampf(linear, 0, 1) * SRGB_STEPS + 0.5f)]; }

/* Half the size, each pixel the mean of the two by two under it (or the
 * one or two where a side is one already). */
typedef enum { AVERAGE_PLAIN, AVERAGE_SRGB, AVERAGE_NORMAL } average_kind;

static void halve_bytes(const uint8_t *from, uint32_t width, uint32_t height, uint8_t *into, average_kind kind, const srgb_tables *tables)
{
    uint32_t next_width = width > 1 ? width / 2 : 1, next_height = height > 1 ? height / 2 : 1;
    for (uint32_t y = 0; y < next_height; y++)
        for (uint32_t x = 0; x < next_width; x++) {
            uint32_t x0 = min_u32(x * 2, width - 1), x1 = min_u32(x * 2 + 1, width - 1);
            uint32_t y0 = min_u32(y * 2, height - 1), y1 = min_u32(y * 2 + 1, height - 1);
            const uint8_t *corners[4] = { from + ((size_t)y0 * width + x0) * 4, from + ((size_t)y0 * width + x1) * 4, from + ((size_t)y1 * width + x0) * 4,
                                          from + ((size_t)y1 * width + x1) * 4 };
            uint8_t *out = into + ((size_t)y * next_width + x) * 4;
            if (kind == AVERAGE_SRGB) {
                for (uint32_t channel = 0; channel < 3; channel++) {
                    float sum = 0;
                    for (uint32_t at = 0; at < 4; at++) sum += tables->linear[corners[at][channel]];
                    out[channel] = srgb_byte(tables, sum * 0.25f);
                }
            } else if (kind == AVERAGE_NORMAL) {
                vec3 sum = v3(0, 0, 0);
                for (uint32_t at = 0; at < 4; at++)
                    sum = v3_add(sum, v3(corners[at][0] / 127.5f - 1, corners[at][1] / 127.5f - 1, corners[at][2] / 127.5f - 1));
                vec3 normal = v3_norm_or(sum, v3(0, 0, 1));
                out[0] = (uint8_t)clampf((normal.x + 1) * 127.5f + 0.5f, 0, 255);
                out[1] = (uint8_t)clampf((normal.y + 1) * 127.5f + 0.5f, 0, 255);
                out[2] = (uint8_t)clampf((normal.z + 1) * 127.5f + 0.5f, 0, 255);
            } else {
                for (uint32_t channel = 0; channel < 3; channel++)
                    out[channel] = (uint8_t)((corners[0][channel] + corners[1][channel] + corners[2][channel] + corners[3][channel] + 2) / 4);
            }
            out[3] = (uint8_t)((corners[0][3] + corners[1][3] + corners[2][3] + corners[3][3] + 2) / 4);
        }
}

static void halve_floats(const float *from, uint32_t width, uint32_t height, float *into)
{
    uint32_t next_width = width > 1 ? width / 2 : 1, next_height = height > 1 ? height / 2 : 1;
    for (uint32_t y = 0; y < next_height; y++)
        for (uint32_t x = 0; x < next_width; x++) {
            uint32_t x0 = min_u32(x * 2, width - 1), x1 = min_u32(x * 2 + 1, width - 1);
            uint32_t y0 = min_u32(y * 2, height - 1), y1 = min_u32(y * 2 + 1, height - 1);
            for (uint32_t channel = 0; channel < 4; channel++)
                into[((size_t)y * next_width + x) * 4 + channel] =
                    (from[((size_t)y0 * width + x0) * 4 + channel] + from[((size_t)y0 * width + x1) * 4 + channel] +
                     from[((size_t)y1 * width + x0) * 4 + channel] + from[((size_t)y1 * width + x1) * 4 + channel]) * 0.25f;
        }
}

/* What a picture is kept as, by what the materials show it as. */
static uint32_t format_for(uint32_t usage, bool hdr, bool compress)
{
    if (hdr) return compress ? FX_IMPORT_FORMAT_BC6H : FX_IMPORT_FORMAT_RGBA32F;
    bool color = (usage & FX_IMPORT_USAGE_COLOR) != 0 || usage == 0;
    if (!compress) return color ? FX_IMPORT_FORMAT_RGBA8_SRGB : FX_IMPORT_FORMAT_RGBA8;
    if (color) return FX_IMPORT_FORMAT_BC7_SRGB;
    if (usage & FX_IMPORT_USAGE_NORMAL) return FX_IMPORT_FORMAT_BC5;
    return FX_IMPORT_FORMAT_BC7;
}

/* ------------------------------------------------------------------ DDS */

enum {
    DDS_HEADER = 128,              /* the magic and the header after it */
    DDS_TEN_HEADER = 20,           /* the DX10 header after that */
    DDS_MIP_COUNT_GIVEN = 0x20000,
    DDS_FOUR_CC = 0x4,
    DDS_CUBE = 0x200,
    DDS_VOLUME = 0x200000,
    DDS_TEXTURE_2D = 3,
    DDS_TEN_CUBE = 0x4,
};

static uint32_t word_at(const uint8_t *bytes, size_t at)
{
    return bytes[at] | (uint32_t)bytes[at + 1] << 8 | (uint32_t)bytes[at + 2] << 16 | (uint32_t)bytes[at + 3] << 24;
}

static uint32_t four_cc(const char *name) { return word_at((const uint8_t *)name, 0); }

/* The format of a DDS picture's blocks, or nought for one not kept: sRGB as the file says, or as a material shows it
 * where the file does not tell. */
static uint32_t dds_format(const uint8_t *bytes, size_t size, bool color, size_t *data_at)
{
    uint32_t code = word_at(bytes, 84), plain = 0, srgb = 0;
    *data_at = DDS_HEADER;
    if (!(word_at(bytes, 80) & DDS_FOUR_CC) || (word_at(bytes, 112) & (DDS_CUBE | DDS_VOLUME))) return 0;
    if (code == four_cc("DXT1")) plain = FX_IMPORT_FORMAT_BC1, srgb = FX_IMPORT_FORMAT_BC1_SRGB;
    else if (code == four_cc("DXT5")) plain = FX_IMPORT_FORMAT_BC3, srgb = FX_IMPORT_FORMAT_BC3_SRGB;
    else if (code == four_cc("ATI1") || code == four_cc("BC4U")) return FX_IMPORT_FORMAT_BC4;
    else if (code == four_cc("ATI2") || code == four_cc("BC5U")) return FX_IMPORT_FORMAT_BC5;
    else if (code == four_cc("DX10") && size >= DDS_HEADER + DDS_TEN_HEADER) {
        *data_at = DDS_HEADER + DDS_TEN_HEADER;
        if (word_at(bytes, 132) != DDS_TEXTURE_2D || (word_at(bytes, 136) & DDS_TEN_CUBE) || word_at(bytes, 140) > 1) return 0;
        switch (word_at(bytes, 128)) {
            case 70: case 71: plain = FX_IMPORT_FORMAT_BC1, srgb = FX_IMPORT_FORMAT_BC1_SRGB; break;
            case 72: return FX_IMPORT_FORMAT_BC1_SRGB;
            case 76: case 77: plain = FX_IMPORT_FORMAT_BC3, srgb = FX_IMPORT_FORMAT_BC3_SRGB; break;
            case 78: return FX_IMPORT_FORMAT_BC3_SRGB;
            case 79: case 80: return FX_IMPORT_FORMAT_BC4;
            case 82: case 83: return FX_IMPORT_FORMAT_BC5;
            case 94: case 95: return FX_IMPORT_FORMAT_BC6H;
            case 97: case 98: plain = FX_IMPORT_FORMAT_BC7, srgb = FX_IMPORT_FORMAT_BC7_SRGB; break;
            case 99: return FX_IMPORT_FORMAT_BC7_SRGB;
            default: return 0;
        }
    }
    return color ? srgb : plain;
}

/* A DDS picture's blocks as they are, its mips past the size asked left out. */
static void dds_take(import_context *context, fx_import_image *image, uint32_t max_size)
{
    const uint8_t *bytes = image->encoded;
    size_t size = image->encoded_size, data_at;
    const char *name = image->name != NULL ? image->name : "";
    bool color = (image->usage & FX_IMPORT_USAGE_COLOR) != 0 || image->usage == 0;
    uint32_t format = size >= DDS_HEADER ? dds_format(bytes, size, color, &data_at) : 0;
    uint32_t height = size >= DDS_HEADER ? word_at(bytes, 12) : 0, width = size >= DDS_HEADER ? word_at(bytes, 16) : 0;
    if (format == 0 || width == 0 || height == 0) {
        import_note(context, "the picture %s is a DDS of a kind not read: only BC1, BC3, BC4, BC5, BC6H and BC7 pictures are", name);
        return;
    }
    uint32_t stored = (word_at(bytes, 8) & DDS_MIP_COUNT_GIVEN) && word_at(bytes, 28) > 0 ? word_at(bytes, 28) : 1;
    /* Each mip where the file has it, up to the last whole one. */
    size_t offsets[FX_IMPORT_MAX_MIPS], sizes[FX_IMPORT_MAX_MIPS], at = data_at;
    uint32_t mips = 0;
    while (mips < stored && mips < FX_IMPORT_MAX_MIPS) {
        uint32_t mip_width = width >> mips ? width >> mips : 1, mip_height = height >> mips ? height >> mips : 1;
        size_t mip_size = (size_t)fx_import_compressed_size(format, mip_width, mip_height);
        if (mip_size > size - at) break;
        offsets[mips] = at, sizes[mips] = mip_size;
        at += mip_size;
        mips++;
        if (mip_width == 1 && mip_height == 1) break;
    }
    if (mips == 0) {
        import_note(context, "the picture %s ends early: it is left out", name);
        return;
    }
    if (mips < stored) import_note(context, "the picture %s ends early: %u of its %u mips are kept", name, mips, stored);
    uint32_t first = 0;
    while (max_size > 0 && first + 1 < mips && ((width >> first) > max_size || (height >> first) > max_size)) first++;
    uint64_t total = 0;
    for (uint32_t mip = first; mip < mips; mip++) {
        image->mip_offsets[mip - first] = (uint32_t)total;
        image->mip_sizes[mip - first] = (uint32_t)sizes[mip];
        total += sizes[mip];
    }
    uint8_t *data = KEEP_ARRAY(context, uint8_t, total + 1);
    memcpy(data, bytes + offsets[first], (size_t)total);
    image->width = width >> first ? width >> first : 1;
    image->height = height >> first ? height >> first : 1;
    image->format = format;
    image->mip_count = mips - first;
    image->data_size = total;
    image->data = data;
}

/* ------------------------------------------------------------- the rest */

void image_process(import_context *context, fx_import_image *image, uint32_t flags, uint32_t max_size)
{
    if (image->encoded == NULL || image->encoded_size == 0) return;
    if (image->encoded_size >= 4 && memcmp(image->encoded, "DDS ", 4) == 0) {
        dds_take(context, image, max_size);
        return;
    }
    srgb_tables *tables = SCRATCH_ARRAY(context, srgb_tables, 1);
    make_tables(tables);
    /* What the file is was checked as it was made: its checksums are not worked out again. */
    fx_image_decode_options decoding = fx_image_default_decode_options();
    decoding.verify_checksums = 0;
    fx_image_plan plan;
    fx_image_status status = fx_image_plan_decode(image->encoded, image->encoded_size, &decoding, &plan);
    if (status != FX_IMAGE_OK) {
        import_note(context, "the picture %s does not decode (%d)", image->name != NULL ? image->name : "", (int)status);
        return;
    }
    bool hdr = plan.kind == FX_IMAGE_KIND_HDR;
    bool compress = (flags & FX_IMPORT_COMPRESS_IMAGES) != 0;
    uint32_t format = format_for(image->usage, hdr, compress);
    uint32_t pixel_size = hdr ? 16 : 4;
    void *scratch = plan.scratch_size > 0 ? import_scratch(context, (size_t)plan.scratch_size) : NULL;
    uint8_t *pixels = import_scratch(context, (size_t)plan.pixels_size * (hdr ? 4 : 1));
    status = hdr ? fx_image_decode_float(image->encoded, image->encoded_size, &plan, pixels, scratch)
                 : fx_image_decode(image->encoded, image->encoded_size, &plan, pixels, scratch);
    if (status != FX_IMAGE_OK && status != FX_IMAGE_TRUNCATED) {
        import_note(context, "the picture %s does not decode (%d)", image->name != NULL ? image->name : "", (int)status);
        return;
    }
    if (status == FX_IMAGE_TRUNCATED) import_note(context, "the picture %s ends early: what there was of it is kept", image->name != NULL ? image->name : "");
    average_kind kind = format == FX_IMPORT_FORMAT_BC5 || ((image->usage & FX_IMPORT_USAGE_NORMAL) && !(image->usage & FX_IMPORT_USAGE_COLOR))
                            ? AVERAGE_NORMAL
                            : (format == FX_IMPORT_FORMAT_BC7_SRGB || format == FX_IMPORT_FORMAT_RGBA8_SRGB) ? AVERAGE_SRGB : AVERAGE_PLAIN;

    /* Halved until it fits the size asked. */
    uint32_t width = plan.width, height = plan.height;
    while (max_size > 0 && (width > max_size || height > max_size) && (width > 1 || height > 1)) {
        uint8_t *smaller = import_scratch(context, (size_t)(width > 1 ? width / 2 : 1) * (height > 1 ? height / 2 : 1) * pixel_size);
        if (hdr) halve_floats((const float *)pixels, width, height, (float *)smaller);
        else halve_bytes(pixels, width, height, smaller, kind, tables);
        pixels = smaller;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }

    /* Every mip, the largest first, each made from the one before. */
    uint32_t mip_count = 1;
    while (mip_count < FX_IMPORT_MAX_MIPS && ((width >> (mip_count - 1)) > 1 || (height >> (mip_count - 1)) > 1)) mip_count++;
    uint64_t total = 0;
    for (uint32_t mip = 0; mip < mip_count; mip++) {
        uint32_t mip_width = width >> mip ? width >> mip : 1, mip_height = height >> mip ? height >> mip : 1;
        image->mip_offsets[mip] = (uint32_t)total;
        image->mip_sizes[mip] = (uint32_t)fx_import_compressed_size(format, mip_width, mip_height);
        total += image->mip_sizes[mip];
    }
    if (total > UINT32_MAX) import_fail(context, FX_IMPORT_OUT_OF_MEMORY);
    uint8_t *data = KEEP_ARRAY(context, uint8_t, total + 1);
    uint8_t *level = pixels;
    uint32_t level_width = width, level_height = height;
    for (uint32_t mip = 0; mip < mip_count; mip++) {
        uint8_t *into = data + image->mip_offsets[mip];
        if (compress) {
            fx_import_status made = fx_import_compress(format, level, level_width, level_height, into);
            if (made != FX_IMPORT_OK) import_fail(context, made);
        } else {
            memcpy(into, level, (size_t)level_width * level_height * pixel_size);
        }
        if (mip + 1 == mip_count) break;
        uint32_t next_width = level_width > 1 ? level_width / 2 : 1, next_height = level_height > 1 ? level_height / 2 : 1;
        uint8_t *next = import_scratch(context, (size_t)next_width * next_height * pixel_size);
        if (hdr) halve_floats((const float *)level, level_width, level_height, (float *)next);
        else halve_bytes(level, level_width, level_height, next, kind, tables);
        level = next;
        level_width = next_width, level_height = next_height;
    }
    image->width = width;
    image->height = height;
    image->format = format;
    image->mip_count = mip_count;
    image->data_size = total;
    image->data = data;
    if (flags & FX_IMPORT_KEEP_IMAGE_PIXELS) {
        size_t size = (size_t)width * height * pixel_size;
        uint8_t *kept = KEEP_ARRAY(context, uint8_t, size);
        memcpy(kept, pixels, size);
        image->pixels = kept;
    }
}
