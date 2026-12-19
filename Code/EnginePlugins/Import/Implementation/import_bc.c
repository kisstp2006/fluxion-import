/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* Block compression, 4x4 pixels into 16 bytes:
 * - BC7 in mode 6: one line through RGBA, 7-bit endpoints and a shared
 *   bit each, sixteen steps. It needs no partition table, so every block
 *   is the format's own; colour and data both.
 * - BC5: red and green, each a BC4 block of eight steps or six and the
 *   two ends: a normal map's x and y.
 * - BC6H in mode 11: one line through RGB of unsigned half floats, 10-bit
 *   endpoints, sixteen steps: light past one.
 * Each line is found along the block's main axis, then its ends are worked
 * out again by least squares from the steps its pixels took. Decoding reads
 * the modes written here, and for checking a DDS picture's BC1, BC3 and
 * BC4 as well. */

#include <float.h>

#include "import_internal.h"

enum { BLOCK_PIXELS = 16, BLOCK_BYTES = 16, REFINE_PASSES = 2 };

/* Steps of a 4-bit index, out of 64: BC7's and BC6H's. */
static const uint8_t weights4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

/* ------------------------------------------------------------------ bits */

typedef struct bit_writer {
    uint8_t *bytes;
    uint32_t at;
} bit_writer;

static void put_bits(bit_writer *writer, uint32_t value, uint32_t count)
{
    for (uint32_t bit = 0; bit < count; bit++, writer->at++)
        if (value >> bit & 1) writer->bytes[writer->at >> 3] |= (uint8_t)(1u << (writer->at & 7));
}

typedef struct bit_reader {
    const uint8_t *bytes;
    uint32_t at;
} bit_reader;

static uint32_t get_bits(bit_reader *reader, uint32_t count)
{
    uint32_t value = 0;
    for (uint32_t bit = 0; bit < count; bit++, reader->at++) value |= (uint32_t)(reader->bytes[reader->at >> 3] >> (reader->at & 7) & 1) << bit;
    return value;
}

/* ------------------------------------------------------------- the line */

/* The block's main axis through `channels` numbers a pixel, by power
 * iteration on their covariance. */
static void main_axis(const float pixels[BLOCK_PIXELS][4], uint32_t channels, float mean[4], float axis[4])
{
    for (uint32_t channel = 0; channel < 4; channel++) mean[channel] = 0, axis[channel] = 0;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++)
        for (uint32_t channel = 0; channel < channels; channel++) mean[channel] += pixels[pixel][channel] / BLOCK_PIXELS;
    float covariance[4][4] = { { 0 } };
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++)
        for (uint32_t row = 0; row < channels; row++)
            for (uint32_t column = 0; column < channels; column++)
                covariance[row][column] += (pixels[pixel][row] - mean[row]) * (pixels[pixel][column] - mean[column]);
    /* Start from the widest channel's way, so a grey block finds its line. */
    uint32_t widest = 0;
    for (uint32_t channel = 1; channel < channels; channel++)
        if (covariance[channel][channel] > covariance[widest][widest]) widest = channel;
    for (uint32_t channel = 0; channel < channels; channel++) axis[channel] = covariance[widest][channel];
    for (uint32_t iteration = 0; iteration < 8; iteration++) {
        float next[4] = { 0 }, length = 0;
        for (uint32_t row = 0; row < channels; row++) {
            for (uint32_t column = 0; column < channels; column++) next[row] += covariance[row][column] * axis[column];
            length += next[row] * next[row];
        }
        if (length <= 1e-20f) break;
        length = 1 / sqrtf(length);
        for (uint32_t channel = 0; channel < channels; channel++) axis[channel] = next[channel] * length;
    }
    float length = 0;
    for (uint32_t channel = 0; channel < channels; channel++) length += axis[channel] * axis[channel];
    if (length <= 1e-20f) {
        for (uint32_t channel = 0; channel < channels; channel++) axis[channel] = 0;
        return;
    }
    length = 1 / sqrtf(length);
    for (uint32_t channel = 0; channel < channels; channel++) axis[channel] *= length;
}

/* The ends of the line through the pixels: where they lie furthest along it. */
static void line_ends(const float pixels[BLOCK_PIXELS][4], uint32_t channels, float low, float high, float ends[2][4])
{
    float mean[4], axis[4];
    main_axis(pixels, channels, mean, axis);
    float least = FLT_MAX, most = -FLT_MAX;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        float along = 0;
        for (uint32_t channel = 0; channel < channels; channel++) along += (pixels[pixel][channel] - mean[channel]) * axis[channel];
        least = minf(least, along), most = maxf(most, along);
    }
    for (uint32_t channel = 0; channel < channels; channel++) {
        ends[0][channel] = clampf(mean[channel] + axis[channel] * least, low, high);
        ends[1][channel] = clampf(mean[channel] + axis[channel] * most, low, high);
    }
}

/* The ends that best give the pixels the steps they took, by least
 * squares, each channel apart: false where the steps are all one. */
static bool refit_ends(const float pixels[BLOCK_PIXELS][4], uint32_t channels, const uint8_t *indices, float low, float high, float ends[2][4])
{
    float aa = 0, ab = 0, bb = 0, ax[4] = { 0 }, bx[4] = { 0 };
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        float b = weights4[indices[pixel]] / 64.0f, a = 1 - b;
        aa += a * a, ab += a * b, bb += b * b;
        for (uint32_t channel = 0; channel < channels; channel++) ax[channel] += a * pixels[pixel][channel], bx[channel] += b * pixels[pixel][channel];
    }
    float determinant = aa * bb - ab * ab;
    if (fabsf(determinant) < 1e-6f) return false;
    for (uint32_t channel = 0; channel < channels; channel++) {
        ends[0][channel] = clampf((ax[channel] * bb - bx[channel] * ab) / determinant, low, high);
        ends[1][channel] = clampf((bx[channel] * aa - ax[channel] * ab) / determinant, low, high);
    }
    return true;
}

/* -------------------------------------------------------------------- BC7 */

typedef struct bc7_block {
    uint8_t ends[2][4];           /* 7-bit */
    uint8_t shared[2];            /* each end's low bit */
    uint8_t indices[BLOCK_PIXELS];
    float error;
} bc7_block;

static int bc7_quantise(float value, uint32_t shared)
{
    int quantised = (int)floorf((value - (float)shared) * 0.5f + 0.5f);
    return quantised < 0 ? 0 : quantised > 127 ? 127 : quantised;
}

/* Each pixel's nearest of the sixteen steps between the block's ends, and
 * the error over them all. */
static void bc7_assign(const float pixels[BLOCK_PIXELS][4], bc7_block *block)
{
    int palette[16][4];
    int low[4], high[4];
    for (uint32_t channel = 0; channel < 4; channel++) {
        low[channel] = block->ends[0][channel] << 1 | block->shared[0];
        high[channel] = block->ends[1][channel] << 1 | block->shared[1];
    }
    for (uint32_t step = 0; step < 16; step++)
        for (uint32_t channel = 0; channel < 4; channel++)
            palette[step][channel] = ((64 - weights4[step]) * low[channel] + weights4[step] * high[channel] + 32) >> 6;
    float span[4], span_length = 0;
    for (uint32_t channel = 0; channel < 4; channel++) span[channel] = (float)(high[channel] - low[channel]), span_length += span[channel] * span[channel];
    block->error = 0;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        /* Where it falls along the line, then the steps either side of that. */
        float along = 0;
        for (uint32_t channel = 0; channel < 4; channel++) along += (pixels[pixel][channel] - (float)low[channel]) * span[channel];
        int guess = span_length > 0 ? (int)(along / span_length * 15 + 0.5f) : 0;
        guess = guess < 0 ? 0 : guess > 15 ? 15 : guess;
        float best = FLT_MAX;
        int chosen = guess;
        for (int step = guess - 1; step <= guess + 1; step++) {
            if (step < 0 || step > 15) continue;
            float error = 0;
            for (uint32_t channel = 0; channel < 4; channel++) {
                float apart = pixels[pixel][channel] - (float)palette[step][channel];
                error += apart * apart;
            }
            if (error < best) best = error, chosen = step;
        }
        block->indices[pixel] = (uint8_t)chosen;
        block->error += best;
    }
}

/* The best block for ends `ends`, over the shared bits an opaque block may have. */
static void bc7_try(const float pixels[BLOCK_PIXELS][4], const float ends[2][4], bool opaque, bc7_block *best)
{
    for (uint32_t bits = opaque ? 3 : 0; bits < 4; bits++) {
        bc7_block block;
        block.shared[0] = (uint8_t)(bits & 1), block.shared[1] = (uint8_t)(bits >> 1);
        for (uint32_t end = 0; end < 2; end++)
            for (uint32_t channel = 0; channel < 4; channel++) block.ends[end][channel] = (uint8_t)bc7_quantise(ends[end][channel], block.shared[end]);
        /* An opaque block stays opaque: 127 and a set bit is 255. */
        if (opaque) block.ends[0][3] = block.ends[1][3] = 127;
        bc7_assign(pixels, &block);
        if (block.error < best->error) *best = block;
    }
}

static void bc7_encode(const uint8_t *rgba, uint8_t *out)
{
    float pixels[BLOCK_PIXELS][4];
    bool opaque = true;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        for (uint32_t channel = 0; channel < 4; channel++) pixels[pixel][channel] = rgba[pixel * 4 + channel];
        opaque &= rgba[pixel * 4 + 3] == 255;
    }
    float ends[2][4];
    line_ends(pixels, opaque ? 3 : 4, 0, 255, ends);
    if (opaque) ends[0][3] = ends[1][3] = 255;
    bc7_block best;
    best.error = FLT_MAX;
    bc7_try(pixels, (const float(*)[4])ends, opaque, &best);
    for (uint32_t pass = 0; pass < REFINE_PASSES && best.error > 0; pass++) {
        if (!refit_ends(pixels, opaque ? 3 : 4, best.indices, 0, 255, ends)) break;
        if (opaque) ends[0][3] = ends[1][3] = 255;
        float before = best.error;
        bc7_try(pixels, (const float(*)[4])ends, opaque, &best);
        if (!(best.error < before)) break;
    }
    /* The first pixel's index has no top bit: the ends swapped where it would. */
    if (best.indices[0] & 8) {
        for (uint32_t channel = 0; channel < 4; channel++) {
            uint8_t swap = best.ends[0][channel];
            best.ends[0][channel] = best.ends[1][channel];
            best.ends[1][channel] = swap;
        }
        uint8_t swap = best.shared[0];
        best.shared[0] = best.shared[1];
        best.shared[1] = swap;
        for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) best.indices[pixel] = (uint8_t)(15 - best.indices[pixel]);
    }
    memset(out, 0, BLOCK_BYTES);
    bit_writer writer = { out, 0 };
    put_bits(&writer, 1u << 6, 7);
    for (uint32_t channel = 0; channel < 4; channel++) {
        put_bits(&writer, best.ends[0][channel], 7);
        put_bits(&writer, best.ends[1][channel], 7);
    }
    put_bits(&writer, best.shared[0], 1);
    put_bits(&writer, best.shared[1], 1);
    put_bits(&writer, best.indices[0], 3);
    for (uint32_t pixel = 1; pixel < BLOCK_PIXELS; pixel++) put_bits(&writer, best.indices[pixel], 4);
}

static bool bc7_decode(const uint8_t *block, uint8_t *rgba)
{
    if ((block[0] & 0x7F) != 1u << 6) return false;
    bit_reader reader = { block, 7 };
    uint32_t ends[2][4];
    for (uint32_t channel = 0; channel < 4; channel++) {
        ends[0][channel] = get_bits(&reader, 7);
        ends[1][channel] = get_bits(&reader, 7);
    }
    uint32_t shared[2] = { get_bits(&reader, 1), get_bits(&reader, 1) };
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        uint32_t index = get_bits(&reader, pixel == 0 ? 3 : 4);
        for (uint32_t channel = 0; channel < 4; channel++) {
            uint32_t low = ends[0][channel] << 1 | shared[0], high = ends[1][channel] << 1 | shared[1];
            rgba[pixel * 4 + channel] = (uint8_t)(((64 - weights4[index]) * low + weights4[index] * high + 32) >> 6);
        }
    }
    return true;
}

/* -------------------------------------------------------------------- BC4 */

static void bc4_palette(uint32_t first, uint32_t second, int palette[8])
{
    palette[0] = (int)first, palette[1] = (int)second;
    if (first > second) {
        for (int step = 1; step < 7; step++) palette[step + 1] = ((7 - step) * (int)first + step * (int)second + 3) / 7;
    } else {
        for (int step = 1; step < 5; step++) palette[step + 1] = ((5 - step) * (int)first + step * (int)second + 2) / 5;
        palette[6] = 0, palette[7] = 255;
    }
}

static uint32_t bc4_assign(const uint8_t *values, uint32_t stride, const int palette[8], uint8_t *indices)
{
    uint32_t error = 0;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        int value = values[pixel * stride];
        uint32_t best = UINT32_MAX;
        for (uint32_t step = 0; step < 8; step++) {
            uint32_t apart = (uint32_t)abs(value - palette[step]);
            if (apart * apart < best) best = apart * apart, indices[pixel] = (uint8_t)step;
        }
        error += best;
    }
    return error;
}

/* One channel - every `stride`th byte - as a BC4 block: eight steps between
 * its least and most, or six and nought and 255, whichever is nearer. */
static void bc4_encode(const uint8_t *values, uint32_t stride, uint8_t *out)
{
    uint32_t least = 255, most = 0, inner_least = 255, inner_most = 0;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        uint32_t value = values[pixel * stride];
        least = value < least ? value : least;
        most = value > most ? value : most;
        if (value != 0 && value != 255) {
            inner_least = value < inner_least ? value : inner_least;
            inner_most = value > inner_most ? value : inner_most;
        }
    }
    int palette[8];
    uint8_t indices[BLOCK_PIXELS], other[BLOCK_PIXELS];
    uint32_t first = most, second = least;
    if (first == second) {
        /* One value: the six-step form holds it with every index nought. */
        first = second = least;
    }
    bc4_palette(first, second, palette);
    uint32_t error = bc4_assign(values, stride, palette, indices);
    if (inner_least <= inner_most && error > 0) {
        int six[8];
        bc4_palette(inner_least, inner_most, six);
        uint32_t six_error = bc4_assign(values, stride, six, other);
        if (six_error < error) {
            first = inner_least, second = inner_most;
            memcpy(indices, other, sizeof indices);
        }
    }
    out[0] = (uint8_t)first, out[1] = (uint8_t)second;
    uint64_t bits = 0;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) bits |= (uint64_t)indices[pixel] << (pixel * 3);
    for (uint32_t at = 0; at < 6; at++) out[2 + at] = (uint8_t)(bits >> (at * 8));
}

static void bc4_decode(const uint8_t *block, uint8_t *values, uint32_t stride)
{
    int palette[8];
    bc4_palette(block[0], block[1], palette);
    uint64_t bits = 0;
    for (uint32_t at = 0; at < 6; at++) bits |= (uint64_t)block[2 + at] << (at * 8);
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) values[pixel * stride] = (uint8_t)palette[bits >> (pixel * 3) & 7];
}

/* ------------------------------------------------------------------- BC6H */

/* A float as an unsigned half's bits: nought for less, the largest for more. */
static uint32_t half_of(float value)
{
    if (!(value > 0)) return 0;
    if (value >= 65504.0f) return 0x7BFF;
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    int exponent = (int)(bits >> 23 & 0xFF) - 127 + 15;
    uint32_t mantissa = bits & 0x7FFFFF;
    if (exponent <= 0) {
        if (exponent < -10) return 0;
        mantissa |= 0x800000;
        uint32_t shift = (uint32_t)(14 - exponent);
        uint32_t half = mantissa >> shift;
        if ((mantissa >> (shift - 1)) & 1) half++;
        return half;
    }
    uint32_t half = (uint32_t)exponent << 10 | mantissa >> 13;
    if (mantissa & 0x1000) half++;
    return half > 0x7BFF ? 0x7BFF : half;
}

static float float_of_half(uint32_t half)
{
    uint32_t exponent = half >> 10 & 0x1F, mantissa = half & 0x3FF;
    if (exponent == 0) return (float)mantissa / 16777216.0f;
    uint32_t bits = (exponent - 15 + 127) << 23 | mantissa << 13;
    float out;
    memcpy(&out, &bits, sizeof out);
    return out;
}

/* A 10-bit endpoint to sixteen bits, as an unsigned BC6H block widens it. */
static uint32_t bc6_widen(uint32_t value)
{
    if (value == 0) return 0;
    if (value == 1023) return 0xFFFF;
    return ((value << 16) + 0x8000) >> 10;
}

static uint32_t bc6_step(uint32_t low, uint32_t high, uint32_t index)
{
    uint32_t mixed = ((64 - weights4[index]) * bc6_widen(low) + weights4[index] * bc6_widen(high) + 32) >> 6;
    return (mixed * 31) >> 6;
}

typedef struct bc6_block {
    uint16_t ends[2][3];
    uint8_t indices[BLOCK_PIXELS];
    float error;
} bc6_block;

static void bc6_assign(const float halves[BLOCK_PIXELS][4], bc6_block *block)
{
    float palette[16][3];
    for (uint32_t step = 0; step < 16; step++)
        for (uint32_t channel = 0; channel < 3; channel++) palette[step][channel] = (float)bc6_step(block->ends[0][channel], block->ends[1][channel], step);
    float span[3], span_length = 0;
    for (uint32_t channel = 0; channel < 3; channel++) span[channel] = palette[15][channel] - palette[0][channel], span_length += span[channel] * span[channel];
    block->error = 0;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        float along = 0;
        for (uint32_t channel = 0; channel < 3; channel++) along += (halves[pixel][channel] - palette[0][channel]) * span[channel];
        int guess = span_length > 0 ? (int)(along / span_length * 15 + 0.5f) : 0;
        guess = guess < 0 ? 0 : guess > 15 ? 15 : guess;
        float best = FLT_MAX;
        int chosen = guess;
        for (int step = guess - 2; step <= guess + 2; step++) {
            if (step < 0 || step > 15) continue;
            float error = 0;
            for (uint32_t channel = 0; channel < 3; channel++) {
                float apart = halves[pixel][channel] - palette[step][channel];
                error += apart * apart;
            }
            if (error < best) best = error, chosen = step;
        }
        block->indices[pixel] = (uint8_t)chosen;
        block->error += best;
    }
}

/* Ends in the widened space, as 10-bit endpoints. */
static void bc6_try(const float halves[BLOCK_PIXELS][4], const float ends[2][4], bc6_block *best)
{
    bc6_block block;
    for (uint32_t end = 0; end < 2; end++)
        for (uint32_t channel = 0; channel < 3; channel++) {
            /* A half h comes of a widened value w as w * 31 / 64, and w of an endpoint q as q * 64 + 32. */
            float widened = ends[end][channel] * 64.0f / 31.0f;
            float endpoint = (widened - 32.0f) / 64.0f;
            block.ends[end][channel] = (uint16_t)clampf(floorf(endpoint + 0.5f), 0, 1023);
        }
    bc6_assign(halves, &block);
    if (block.error < best->error) *best = block;
}

static void bc6_encode(const float *rgba, uint8_t *out)
{
    float halves[BLOCK_PIXELS][4];
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        for (uint32_t channel = 0; channel < 3; channel++) halves[pixel][channel] = (float)half_of(rgba[pixel * 4 + channel]);
        halves[pixel][3] = 0;
    }
    float ends[2][4];
    line_ends((const float(*)[4])halves, 3, 0, 0x7BFF, ends);
    bc6_block best;
    best.error = FLT_MAX;
    bc6_try((const float(*)[4])halves, (const float(*)[4])ends, &best);
    for (uint32_t pass = 0; pass < REFINE_PASSES && best.error > 0; pass++) {
        if (!refit_ends((const float(*)[4])halves, 3, best.indices, 0, 0x7BFF, ends)) break;
        float before = best.error;
        bc6_try((const float(*)[4])halves, (const float(*)[4])ends, &best);
        if (!(best.error < before)) break;
    }
    if (best.indices[0] & 8) {
        for (uint32_t channel = 0; channel < 3; channel++) {
            uint16_t swap = best.ends[0][channel];
            best.ends[0][channel] = best.ends[1][channel];
            best.ends[1][channel] = swap;
        }
        for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) best.indices[pixel] = (uint8_t)(15 - best.indices[pixel]);
    }
    memset(out, 0, BLOCK_BYTES);
    bit_writer writer = { out, 0 };
    /* Mode 11: its five bits read 00011, the first two first. */
    put_bits(&writer, 0x03, 5);
    for (uint32_t end = 0; end < 2; end++)
        for (uint32_t channel = 0; channel < 3; channel++) put_bits(&writer, best.ends[end][channel], 10);
    put_bits(&writer, best.indices[0], 3);
    for (uint32_t pixel = 1; pixel < BLOCK_PIXELS; pixel++) put_bits(&writer, best.indices[pixel], 4);
}

static bool bc6_decode(const uint8_t *block, float *rgba)
{
    if ((block[0] & 0x1F) != 0x03) return false;
    bit_reader reader = { block, 5 };
    uint32_t ends[2][3];
    for (uint32_t end = 0; end < 2; end++)
        for (uint32_t channel = 0; channel < 3; channel++) ends[end][channel] = get_bits(&reader, 10);
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
        uint32_t index = get_bits(&reader, pixel == 0 ? 3 : 4);
        for (uint32_t channel = 0; channel < 3; channel++) rgba[pixel * 4 + channel] = float_of_half(bc6_step(ends[0][channel], ends[1][channel], index));
        rgba[pixel * 4 + 3] = 1;
    }
    return true;
}

/* ------------------------------------------------------------------- API */

/* The formats made here. */
static bool is_block_format(uint32_t format)
{
    return format == FX_IMPORT_FORMAT_BC7 || format == FX_IMPORT_FORMAT_BC7_SRGB || format == FX_IMPORT_FORMAT_BC5 || format == FX_IMPORT_FORMAT_BC6H;
}

/* A block's bytes, or nought for a format of pixels. */
static uint32_t block_bytes(uint32_t format)
{
    if (is_block_format(format) || (format >= FX_IMPORT_FORMAT_BC3 && format <= FX_IMPORT_FORMAT_BC3_SRGB)) return BLOCK_BYTES;
    return format == FX_IMPORT_FORMAT_BC1 || format == FX_IMPORT_FORMAT_BC1_SRGB || format == FX_IMPORT_FORMAT_BC4 ? BLOCK_BYTES / 2 : 0;
}

/* A BC1 block's colours: two ends in 5:6:5 and two between, or one between and none at all where the first end is
 * not the larger and `four` is not asked, as in BC3. */
static void bc1_decode(const uint8_t *block, uint8_t *rgba, bool four)
{
    uint32_t ends[2] = { block[0] | (uint32_t)block[1] << 8, block[2] | (uint32_t)block[3] << 8 };
    int palette[4][4];
    for (uint32_t end = 0; end < 2; end++) {
        uint32_t red = ends[end] >> 11, green = ends[end] >> 5 & 63, blue = ends[end] & 31;
        palette[end][0] = (int)(red << 3 | red >> 2), palette[end][1] = (int)(green << 2 | green >> 4), palette[end][2] = (int)(blue << 3 | blue >> 2);
        palette[end][3] = 255;
    }
    bool between_two = four || ends[0] > ends[1];
    for (uint32_t channel = 0; channel < 4; channel++) {
        palette[2][channel] = between_two ? (2 * palette[0][channel] + palette[1][channel]) / 3 : (palette[0][channel] + palette[1][channel]) / 2;
        palette[3][channel] = between_two ? (palette[0][channel] + 2 * palette[1][channel]) / 3 : 0;
    }
    uint32_t indices = block[4] | (uint32_t)block[5] << 8 | (uint32_t)block[6] << 16 | (uint32_t)block[7] << 24;
    for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++)
        for (uint32_t channel = 0; channel < 4; channel++) rgba[pixel * 4 + channel] = (uint8_t)palette[indices >> (pixel * 2) & 3][channel];
}

uint64_t fx_import_compressed_size(uint32_t format, uint32_t width, uint32_t height)
{
    if (format == FX_IMPORT_FORMAT_RGBA8 || format == FX_IMPORT_FORMAT_RGBA8_SRGB) return (uint64_t)width * height * 4;
    if (format == FX_IMPORT_FORMAT_RGBA32F) return (uint64_t)width * height * 16;
    return (uint64_t)((width + 3) / 4) * ((height + 3) / 4) * block_bytes(format);
}

fx_import_status fx_import_compress(uint32_t format, const void *pixels, uint32_t width, uint32_t height, uint8_t *out)
{
    if (pixels == NULL || out == NULL || width == 0 || height == 0 || !is_block_format(format)) return FX_IMPORT_INVALID_ARGUMENT;
    bool hdr = format == FX_IMPORT_FORMAT_BC6H;
    uint32_t columns = (width + 3) / 4, rows = (height + 3) / 4;
    for (uint32_t row = 0; row < rows; row++)
        for (uint32_t column = 0; column < columns; column++) {
            /* The block's pixels, the picture's edge repeated past it. */
            uint8_t bytes[BLOCK_PIXELS * 4];
            float numbers[BLOCK_PIXELS * 4];
            for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
                uint32_t x = min_u32(column * 4 + pixel % 4, width - 1), y = min_u32(row * 4 + pixel / 4, height - 1);
                size_t from = ((size_t)y * width + x) * 4;
                if (hdr) memcpy(numbers + pixel * 4, (const float *)pixels + from, sizeof(float) * 4);
                else memcpy(bytes + pixel * 4, (const uint8_t *)pixels + from, 4);
            }
            uint8_t *block = out + ((size_t)row * columns + column) * BLOCK_BYTES;
            if (hdr) {
                bc6_encode(numbers, block);
            } else if (format == FX_IMPORT_FORMAT_BC5) {
                bc4_encode(bytes, 4, block);
                bc4_encode(bytes + 1, 4, block + 8);
            } else {
                bc7_encode(bytes, block);
            }
        }
    return FX_IMPORT_OK;
}

fx_import_status fx_import_decompress(uint32_t format, const uint8_t *blocks, uint32_t width, uint32_t height, void *pixels)
{
    uint32_t size = block_bytes(format);
    if (pixels == NULL || blocks == NULL || width == 0 || height == 0 || size == 0) return FX_IMPORT_INVALID_ARGUMENT;
    bool hdr = format == FX_IMPORT_FORMAT_BC6H;
    uint32_t columns = (width + 3) / 4, rows = (height + 3) / 4;
    for (uint32_t row = 0; row < rows; row++)
        for (uint32_t column = 0; column < columns; column++) {
            const uint8_t *block = blocks + ((size_t)row * columns + column) * size;
            uint8_t bytes[BLOCK_PIXELS * 4];
            float numbers[BLOCK_PIXELS * 4];
            if (hdr) {
                if (!bc6_decode(block, numbers)) return FX_IMPORT_UNSUPPORTED_MODEL;
            } else if (format == FX_IMPORT_FORMAT_BC5 || format == FX_IMPORT_FORMAT_BC4) {
                bc4_decode(block, bytes, 4);
                if (format == FX_IMPORT_FORMAT_BC5) bc4_decode(block + 8, bytes + 1, 4);
                for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
                    if (format == FX_IMPORT_FORMAT_BC4) bytes[pixel * 4 + 1] = 0;
                    bytes[pixel * 4 + 2] = 0, bytes[pixel * 4 + 3] = 255;
                }
            } else if (format == FX_IMPORT_FORMAT_BC1 || format == FX_IMPORT_FORMAT_BC1_SRGB) {
                bc1_decode(block, bytes, false);
            } else if (format == FX_IMPORT_FORMAT_BC3 || format == FX_IMPORT_FORMAT_BC3_SRGB) {
                bc1_decode(block + 8, bytes, true);
                bc4_decode(block, bytes + 3, 4);
            } else if (!bc7_decode(block, bytes)) {
                return FX_IMPORT_UNSUPPORTED_MODEL;
            }
            for (uint32_t pixel = 0; pixel < BLOCK_PIXELS; pixel++) {
                uint32_t x = column * 4 + pixel % 4, y = row * 4 + pixel / 4;
                if (x >= width || y >= height) continue;
                size_t into = ((size_t)y * width + x) * 4;
                if (hdr) memcpy((float *)pixels + into, numbers + pixel * 4, sizeof(float) * 4);
                else memcpy((uint8_t *)pixels + into, bytes + pixel * 4, 4);
            }
        }
    return FX_IMPORT_OK;
}
