/* SPDX-License-Identifier: MIT OR Apache-2.0 */

/* zlib's deflate, read back: what an FBX's compressed arrays are. Stored,
 * fixed and dynamic Huffman blocks, decoded by tables of nine bits with
 * longer codes looked up from there. */

#include "import_internal.h"

enum {
    MAX_BITS = 15,
    LITERAL_CODES = 288,
    DISTANCE_CODES = 32,
    LENGTH_ORDER_CODES = 19,
    FAST_BITS = 9,
    END_OF_BLOCK = 256,
    ZLIB_HEADER = 2,
    DEFLATE_METHOD = 8
};

typedef struct huffman {
    uint16_t fast[1 << FAST_BITS]; /* symbol << 4 | length, or 0 for a longer code */
    uint16_t first_code[MAX_BITS + 2];
    uint16_t first_symbol[MAX_BITS + 2];
    uint32_t max_code[MAX_BITS + 2]; /* past the last code of each length, shifted to 16 bits */
    uint16_t symbols[LITERAL_CODES];
} huffman;

typedef struct bit_reader {
    const uint8_t *at;
    const uint8_t *end;
    uint64_t bits;
    uint32_t count;
} bit_reader;

static void refill(bit_reader *reader)
{
    while (reader->count <= 56) {
        uint64_t byte = reader->at < reader->end ? *reader->at++ : 0;
        reader->bits |= byte << reader->count;
        reader->count += 8;
    }
}

static uint32_t take(bit_reader *reader, uint32_t count)
{
    if (reader->count < count) refill(reader);
    uint32_t value = (uint32_t)(reader->bits & ((1ull << count) - 1));
    reader->bits >>= count;
    reader->count -= count;
    return value;
}

static uint32_t reverse_bits(uint32_t value, uint32_t count)
{
    uint32_t out = 0;
    for (uint32_t bit = 0; bit < count; bit++) out = out << 1 | (value >> bit & 1);
    return out;
}

static bool build(huffman *table, const uint8_t *lengths, uint32_t count)
{
    uint32_t length_counts[MAX_BITS + 1] = { 0 };
    memset(table->fast, 0, sizeof table->fast);
    for (uint32_t symbol = 0; symbol < count; symbol++) length_counts[lengths[symbol]]++;
    length_counts[0] = 0;
    uint32_t code = 0, symbol_at = 0;
    uint32_t next_code[MAX_BITS + 2];
    for (uint32_t length = 1; length <= MAX_BITS; length++) {
        next_code[length] = code;
        table->first_code[length] = (uint16_t)code;
        table->first_symbol[length] = (uint16_t)symbol_at;
        code += length_counts[length];
        if (code > (1u << length)) return false;
        table->max_code[length] = code << (16 - length);
        symbol_at += length_counts[length];
        code <<= 1;
    }
    table->max_code[MAX_BITS + 1] = UINT32_MAX;
    for (uint32_t symbol = 0; symbol < count; symbol++) {
        uint32_t length = lengths[symbol];
        if (length == 0) continue;
        uint32_t place = table->first_symbol[length] + next_code[length] - table->first_code[length];
        table->symbols[place] = (uint16_t)symbol;
        if (length <= FAST_BITS) {
            uint32_t reversed = reverse_bits(next_code[length], length);
            for (uint32_t fill = reversed; fill < (1u << FAST_BITS); fill += 1u << length) table->fast[fill] = (uint16_t)(symbol << 4 | length);
        }
        next_code[length]++;
    }
    return true;
}

static int decode(bit_reader *reader, const huffman *table)
{
    if (reader->count < 16) refill(reader);
    uint16_t fast = table->fast[reader->bits & ((1u << FAST_BITS) - 1)];
    if (fast != 0) {
        uint32_t length = fast & 15;
        reader->bits >>= length;
        reader->count -= length;
        return fast >> 4;
    }
    /* A longer code: its bits, most significant first, against each length's range. */
    uint32_t code = reverse_bits((uint32_t)(reader->bits & 0xFFFF), 16);
    for (uint32_t length = FAST_BITS + 1; length <= MAX_BITS; length++) {
        if (code < table->max_code[length]) {
            uint32_t value = code >> (16 - length);
            uint32_t place = table->first_symbol[length] + value - table->first_code[length];
            reader->bits >>= length;
            reader->count -= length;
            return place < LITERAL_CODES ? table->symbols[place] : -1;
        }
    }
    return -1;
}

static const uint16_t length_base[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t length_extra[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t distance_base[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t distance_extra[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
static const uint8_t length_order[LENGTH_ORDER_CODES] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

static bool dynamic_tables(bit_reader *reader, huffman *literals, huffman *distances)
{
    uint32_t literal_count = take(reader, 5) + 257, distance_count = take(reader, 5) + 1, length_count = take(reader, 4) + 4;
    uint8_t code_lengths[LENGTH_ORDER_CODES] = { 0 };
    for (uint32_t at = 0; at < length_count; at++) code_lengths[length_order[at]] = (uint8_t)take(reader, 3);
    huffman lengths_table;
    if (!build(&lengths_table, code_lengths, LENGTH_ORDER_CODES)) return false;
    uint8_t lengths[LITERAL_CODES + DISTANCE_CODES] = { 0 };
    uint32_t total = literal_count + distance_count, at = 0;
    while (at < total) {
        int symbol = decode(reader, &lengths_table);
        if (symbol < 0) return false;
        if (symbol < 16) {
            lengths[at++] = (uint8_t)symbol;
            continue;
        }
        uint32_t repeat;
        uint8_t value = 0;
        if (symbol == 16) {
            if (at == 0) return false;
            value = lengths[at - 1];
            repeat = 3 + take(reader, 2);
        } else if (symbol == 17) {
            repeat = 3 + take(reader, 3);
        } else {
            repeat = 11 + take(reader, 7);
        }
        if (at + repeat > total) return false;
        while (repeat-- > 0) lengths[at++] = value;
    }
    return build(literals, lengths, literal_count) && build(distances, lengths + literal_count, distance_count);
}

bool inflate_zlib(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size)
{
    if (input_size < ZLIB_HEADER || (input[0] & 15) != DEFLATE_METHOD || ((uint32_t)input[0] << 8 | input[1]) % 31 != 0) return false;
    bit_reader reader = { input + ZLIB_HEADER, input + input_size, 0, 0 };
    size_t written = 0;
    huffman *literals = malloc(sizeof(huffman) * 2);
    if (literals == NULL) return false;
    huffman *distances = literals + 1;
    bool ok = true, last = false;
    while (ok && !last) {
        last = take(&reader, 1) != 0;
        uint32_t kind = take(&reader, 2);
        if (kind == 0) {
            /* Stored: from the next byte, its length and that length's complement. */
            uint32_t drop = reader.count % 8;
            take(&reader, drop);
            uint32_t length = take(&reader, 16), complement = take(&reader, 16);
            if ((length ^ 0xFFFF) != complement || written + length > output_size) {
                ok = false;
                break;
            }
            for (uint32_t at = 0; at < length; at++) output[written++] = (uint8_t)take(&reader, 8);
            continue;
        }
        if (kind == 1) {
            uint8_t lengths[LITERAL_CODES + DISTANCE_CODES];
            for (uint32_t at = 0; at < 144; at++) lengths[at] = 8;
            for (uint32_t at = 144; at < 256; at++) lengths[at] = 9;
            for (uint32_t at = 256; at < 280; at++) lengths[at] = 7;
            for (uint32_t at = 280; at < LITERAL_CODES; at++) lengths[at] = 8;
            for (uint32_t at = 0; at < DISTANCE_CODES; at++) lengths[LITERAL_CODES + at] = 5;
            ok = build(literals, lengths, LITERAL_CODES) && build(distances, lengths + LITERAL_CODES, DISTANCE_CODES);
        } else if (kind == 2) {
            ok = dynamic_tables(&reader, literals, distances);
        } else {
            ok = false;
        }
        while (ok) {
            int symbol = decode(&reader, literals);
            if (symbol < 0) {
                ok = false;
            } else if (symbol < END_OF_BLOCK) {
                if (written >= output_size) ok = false;
                else output[written++] = (uint8_t)symbol;
            } else if (symbol == END_OF_BLOCK) {
                break;
            } else {
                symbol -= 257;
                if (symbol >= 29) {
                    ok = false;
                    break;
                }
                uint32_t length = length_base[symbol] + take(&reader, length_extra[symbol]);
                int distance_symbol = decode(&reader, distances);
                if (distance_symbol < 0 || distance_symbol >= 30) {
                    ok = false;
                    break;
                }
                uint32_t distance = distance_base[distance_symbol] + take(&reader, distance_extra[distance_symbol]);
                if (distance > written || written + length > output_size) {
                    ok = false;
                    break;
                }
                const uint8_t *from = output + written - distance;
                uint8_t *into = output + written;
                for (uint32_t at = 0; at < length; at++) into[at] = from[at];
                written += length;
            }
        }
    }
    free(literals);
    return ok && written == output_size;
}
