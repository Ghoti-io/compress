/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Compress.
 *
 * Ghoti.io Compress is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Compress is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file zstd_huf.c
 *
 * Huffman encoder and decoder for the Ghoti.io Compress library.
 *
 * ## Algorithm Overview
 *
 * Huffman coding assigns variable-length codes to symbols based on their
 * frequency. More frequent symbols get shorter codes. This file implements
 * both encoding (for compression) and decoding (for decompression).
 *
 * ## Zstd Huffman Specifics
 *
 * In Zstd:
 * - Huffman is used only for literals (not sequences)
 * - Tree weights: direct (header_byte >= 128, 4-bit packed) or FSE-compressed
 *   (header_byte < 128 = compressed size; used when >127 symbols)
 * - Maximum code length is 11 bits
 * - 4-stream mode for literals section >= 1024 bytes (encoder and decoder)
 *
 * ## Decoding
 *
 * The decoding table has 2^maxBits entries. Each entry contains:
 * - symbol: The decoded symbol (0-255)
 * - nb_bits: Number of bits consumed
 *
 * Decoding uses a reverse bit reader since Zstd Huffman streams are written
 * backwards with a marker bit at the end.
 *
 * ## Encoding
 *
 * The encoder implements:
 *
 * 1. **Tree Building** (two-queue algorithm):
 *    - Sort symbols by frequency
 *    - Repeatedly combine two lowest-frequency nodes
 *    - O(n log n) complexity for n symbols
 *
 * 2. **Code Length Limiting**:
 *    - Zstd limits codes to 11 bits maximum
 *    - If tree produces longer codes, redistribute bit lengths
 *    - Ensures decodable with fixed-size lookup table
 *
 * 3. **Canonical Code Generation**:
 *    - Sort symbols by (bit_length, symbol_value)
 *    - Assign codes sequentially within each bit length
 *    - Enables compact weight representation
 *
 * 4. **Weight Encoding** (RFC 8878 Section 4.2.1.2):
 *    - weight = maxBits + 1 - nb_bits (0 = symbol not present)
 *    - Direct (1..128 symbols): header_byte = 127 + num_weights (>= 128),
 *      then 4-bit weights packed high nibble first.
 *    - FSE-compressed (>127 symbols): header_byte = total compressed size
 *      (< 128), then FSE table header + backward FSE bitstream (see below).
 *
 * 5. **Bitstream Encoding**:
 *    - Write symbols from the last to the first using their Huffman codes,
 *      so that a backward reader recovers them in order
 *    - Add the stop bit (1) above the last code written
 *
 * ## Performance Considerations
 *
 * - Tree building uses insertion sort (O(n²)) which is acceptable for
 *   the maximum 256 symbols. A heap would be faster for larger alphabets.
 * - Code length limiting uses a simple greedy approach rather than the
 *   optimal package-merge algorithm. This may produce slightly longer
 *   codes in rare cases but is much simpler.
 *
 * ## FSE Weight Encoding (>127 symbols)
 *
 * When the Huffman table has more than 127 symbols, weights are too large
 * for the direct 4-bit representation (which is limited to 128 symbols by
 * header_byte - 127). Per RFC 8878 we use FSE-compressed weights:
 *
 * 1. Build a histogram of weight values (0..12, since max code length is 11).
 * 2. Normalize to FSE norm_counts (table_log = 6, sum = 64) with scaling
 *    and adjustment so sum(2^(norm-1)) + num(-1) = 64.
 * 3. Write FSE table header at output+1 (byte 0 reserved for header_byte).
 * 4. Build FSE decoding table from norm_counts
 * (zstd_fse_build_table_from_norm).
 * 5. Encode the weight sequence in REVERSE order using the FSE state machine
 *    (same as sequences): last weight first, output state-update bits, then
 *    initial state (table_log bits), then marker bit. Bitstream is backward.
 * 6. Set header_byte = 1 + header_size + bitstream_size (must be < 128).
 *
 * If compressed size would be >= 128 bytes, we return GCOMP_ERR_LIMIT so the
 * caller (literals encoder) can fall back to raw literals.
 *
 * Reference:
 * https://github.com/facebook/zstd/blob/dev/doc/zstd_compression_format.md
 */

#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/compress/macros.h>
#include "../../core/huffman_lengths.h"
#include "zstd_internal.h"
#include <string.h>

//
// Huffman Constants
//

#define HUF_MAX_BITS 11            ///< Maximum Huffman code length
#define HUF_MAX_SYMBOL_VALUE 255   ///< Maximum symbol value (byte)
#define HUF_MAX_TABLE_SIZE 2048    ///< Maximum table size (2^11)
#define HUF_WEIGHTS_COMPRESSED 128 ///< Threshold for FSE-compressed weights

//
// Reverse Bit Reader (for Huffman streams)
//

typedef struct {
  const uint8_t * src;
  size_t src_size;
  int64_t bit_pos; ///< Number of stream bits not yet consumed
} zstd_huf_rev_reader_t;

static gcomp_status_t zstd_huf_rev_reader_init(
    zstd_huf_rev_reader_t * br, const uint8_t * src, size_t src_size) {
  if (!br || !src) {
    return GCOMP_ERR_INVALID_ARG;
  }
  if (src_size == 0) {
    return GCOMP_ERR_CORRUPT; // A stream the jump table left nothing for.
  }

  br->src = src;
  br->src_size = src_size;

  // Find the highest set bit in the last byte (initialization marker)
  uint8_t last_byte = src[src_size - 1];
  if (last_byte == 0) {
    return GCOMP_ERR_CORRUPT;
  }

  unsigned marker_bit = 7;
  while (marker_bit > 0 && ((last_byte >> marker_bit) & 1) == 0) {
    marker_bit--;
  }

  // RFC 8878 section 4.2.1: the stream ends with a single 1 bit -- the
  // highest set bit of the last byte -- and everything above it is padding.
  // The payload therefore occupies bit indices [0, bit_pos), numbering bits
  // from the least significant bit of byte 0 upwards, and is consumed from
  // the top down.
  br->bit_pos = (int64_t)(src_size * 8 - (8 - marker_bit));

  return GCOMP_OK;
}

static uint32_t zstd_huf_rev_reader_peek(
    const zstd_huf_rev_reader_t * br, unsigned nb_bits) {
  if (nb_bits == 0 || br->bit_pos < (int64_t)nb_bits) {
    return 0;
  }

  // The next nb_bits to consume are the highest unconsumed ones, at bit
  // indices [bit_pos - nb_bits, bit_pos).  Assembling the covering bytes
  // little-endian and shifting down by the offset inside the first byte
  // yields them with bit_pos-1 as the most significant bit, which is the
  // order RFC 8878 section 4.2.1 requires of a backward reader.
  //
  // The window is recomputed from src on every call rather than cached.  The
  // cache this replaced was keyed on a byte index recomputed from the
  // *current* bit_pos, so it went stale without being noticed as soon as
  // bit_pos moved into a different 8-byte window, and returned bits from the
  // wrong offset.
  int64_t start_bit = br->bit_pos - (int64_t)nb_bits;
  size_t first = (size_t)(start_bit >> 3);
  unsigned shift = (unsigned)(start_bit & 7);

  // nb_bits is at most HUF_MAX_BITS (11), so with a shift of up to 7 the
  // field never spans more than three bytes; eight are loaded for simplicity.
  uint64_t acc = 0;
  for (unsigned i = 0; i < 8 && first + i < br->src_size; i++) {
    acc |= (uint64_t)br->src[first + i] << (i * 8);
  }

  return (uint32_t)((acc >> shift) & (((uint64_t)1 << nb_bits) - 1));
}

static void zstd_huf_rev_reader_consume(
    zstd_huf_rev_reader_t * br, unsigned nb_bits) {
  br->bit_pos -= nb_bits;
}

//
// Weight Reading
//

/**
 * @brief Read Huffman weights from direct representation.
 *
 * When header byte >= 128, weights are stored directly as 4-bit values.
 * Number_Of_Symbols = header_byte - 127, stored as 4-bit nibbles.
 */
/**
 * @brief Append the implicit final weight to a decoded weight list.
 *
 * RFC 8878 section 4.2.1.1: a Huffman tree description never transmits the
 * last symbol's weight.  The decoder deduces it, because the weights of a
 * complete tree satisfy sum(2^(weight-1)) == 2^Max_Number_of_Bits: whatever
 * is missing from the next power of two is the final symbol's share, and
 * must itself be a power of two or the description is corrupt.
 *
 * This applies to BOTH tree descriptions, the directly encoded one and the
 * FSE-compressed one.  Applying it only to the FSE path -- and writing the
 * final weight out explicitly to compensate -- produced a description that
 * only our own reader could interpret.
 *
 * @param weights      Weight per symbol; entry [num_explicit] is written.
 * @param num_explicit Number of weights actually present in the stream.
 * @param num_total_out Receives num_explicit + 1.
 * @return GCOMP_OK, or GCOMP_ERR_CORRUPT if no valid final weight exists.
 */
static gcomp_status_t zstd_huf_complete_weights(
    uint8_t * weights, unsigned num_explicit, unsigned * num_total_out) {
  if (num_explicit == 0 || num_explicit > HUF_MAX_SYMBOL_VALUE) {
    return GCOMP_ERR_CORRUPT;
  }

  uint32_t weight_sum = 0;
  for (unsigned i = 0; i < num_explicit; i++) {
    if (weights[i] > HUF_MAX_BITS) {
      return GCOMP_ERR_CORRUPT;
    }
    if (weights[i] > 0) {
      weight_sum += 1U << (weights[i] - 1);
    }
  }

  if (weight_sum == 0) {
    return GCOMP_ERR_CORRUPT;
  }

  uint32_t power = 1;
  while (power <= weight_sum) {
    power <<= 1;
  }

  uint32_t rest = power - weight_sum;
  if (rest == 0 || (rest & (rest - 1)) != 0) {
    return GCOMP_ERR_CORRUPT;
  }

  // last_weight = highbit(rest) + 1
  unsigned last_weight = 1;
  while (rest > 1) {
    rest >>= 1;
    last_weight++;
  }
  if (last_weight > HUF_MAX_BITS) {
    return GCOMP_ERR_CORRUPT;
  }

  weights[num_explicit] = (uint8_t)last_weight;
  *num_total_out = num_explicit + 1;
  return GCOMP_OK;
}

static gcomp_status_t zstd_huf_read_weights_direct(const uint8_t * src,
    unsigned num_explicit, uint8_t * weights, unsigned * num_symbols_out,
    size_t * bytes_read_out) {
  // RFC 8878 section 4.2.1.1: Number_Of_Symbols = headerByte - 127 is the
  // count of weights actually written, each a 4-bit field, high nibble
  // first.  The alphabet is one larger; see zstd_huf_complete_weights().
  size_t bytes_needed = ((size_t)num_explicit + 1) / 2;

  if (num_explicit > HUF_MAX_SYMBOL_VALUE) {
    return GCOMP_ERR_CORRUPT;
  }

  for (unsigned i = 0; i < num_explicit; i++) {
    unsigned byte_idx = i / 2;
    weights[i] =
        (i % 2 == 0) ? (uint8_t)(src[byte_idx] >> 4) : (uint8_t)(src[byte_idx] & 0x0F);
  }

  gcomp_status_t status =
      zstd_huf_complete_weights(weights, num_explicit, num_symbols_out);
  if (status != GCOMP_OK) {
    return status;
  }

  *bytes_read_out = bytes_needed;
  return GCOMP_OK;
}

/**
 * @brief Read Huffman weights from FSE-compressed representation.
 *
 * When header byte < 128, weights are FSE-compressed.
 * Compressed size = header_byte (the raw value)
 *
 * The FSE bitstream contains weights until the sum of weight powers
 * reaches a power of 2 (indicating a complete Huffman tree).
 */
static gcomp_status_t zstd_huf_read_weights_fse(const uint8_t * src,
    size_t src_size, size_t compressed_size, uint8_t * weights,
    unsigned * num_symbols_out, size_t * bytes_read_out) {
  (void)src_size;

  if (compressed_size < 2) {
    // Need at least FSE header + some data
    return GCOMP_ERR_CORRUPT;
  }

  // Build FSE table for weights (max weight value ~12, accuracy log <= 6)
  zstd_fse_entry_t fse_table[64];
  unsigned table_log;
  unsigned max_symbol;
  size_t fse_header_size;

  gcomp_status_t status = zstd_fse_build_decoding_table(src, compressed_size,
      fse_table, 64, &table_log, &max_symbol, &fse_header_size);
  if (status != GCOMP_OK) {
    return status;
  }

  // Initialize bit reader for the FSE bitstream (after the table header)
  //
  // RFC 8878 section 4.2.1.2: the distribution table header and the bitstream
  // that follows it together occupy exactly compressed_size bytes, so the
  // header cannot be the longer of the two.  Subtracting without checking
  // would wrap to a size near SIZE_MAX rather than reporting corruption.
  if (fse_header_size > compressed_size) {
    return GCOMP_ERR_CORRUPT;
  }

  const uint8_t * bitstream = src + fse_header_size;
  size_t bitstream_size = compressed_size - fse_header_size;

  if (bitstream_size == 0) {
    return GCOMP_ERR_CORRUPT;
  }

  // RFC 8878 section 4.2.1.2: the weights are decoded by TWO FSE states that
  // share one distribution table and alternate, State1 taking the
  // even-indexed weights and State2 the odd-indexed ones.  Both are read
  // from the same backward bitstream, State1's initial value first.
  //
  // Decoding with a single state -- which is what this did -- cannot read
  // any conformant stream, and no test noticed because our own encoder
  // never emits FSE-compressed weights.
  zstd_huf_rev_reader_t br;
  status = zstd_huf_rev_reader_init(&br, bitstream, bitstream_size);
  if (status != GCOMP_OK) {
    return status;
  }

  if (br.bit_pos < (int64_t)(2u * table_log)) {
    return GCOMP_ERR_CORRUPT;
  }

  uint32_t state[2];
  state[0] = zstd_huf_rev_reader_peek(&br, table_log);
  zstd_huf_rev_reader_consume(&br, table_log);
  state[1] = zstd_huf_rev_reader_peek(&br, table_log);
  zstd_huf_rev_reader_consume(&br, table_log);

  unsigned num_symbols = 0;
  const unsigned max_symbols = HUF_MAX_SYMBOL_VALUE + 1; // 256
  unsigned turn = 0;

  const uint32_t table_size = 1u << table_log;

  while (num_symbols < max_symbols) {
    if (state[turn] >= table_size) {
      return GCOMP_ERR_CORRUPT;
    }

    const zstd_fse_entry_t * entry = &fse_table[state[turn]];
    uint8_t weight = entry->symbol;

    if (weight > HUF_MAX_BITS) {
      return GCOMP_ERR_CORRUPT;
    }

    weights[num_symbols++] = weight;

    // The weight just emitted is kept; the stream ends at the first state
    // update that would need more bits than remain.  At that point the OTHER
    // state still holds an unread symbol -- the encoder flushed both -- so it
    // contributes the final weight before decoding stops.  Dropping it leaves
    // the weight set one short of completing the tree, and the description is
    // then rejected as corrupt.
    if ((int64_t)entry->nb_bits > br.bit_pos) {
      if (num_symbols >= max_symbols) {
        return GCOMP_ERR_CORRUPT;
      }
      uint32_t other = state[turn ^ 1u];
      if (other >= table_size) {
        return GCOMP_ERR_CORRUPT;
      }
      uint8_t last = fse_table[other].symbol;
      if (last > HUF_MAX_BITS) {
        return GCOMP_ERR_CORRUPT;
      }
      weights[num_symbols++] = last;
      break;
    }

    uint32_t bits = zstd_huf_rev_reader_peek(&br, entry->nb_bits);
    zstd_huf_rev_reader_consume(&br, entry->nb_bits);
    state[turn] = entry->new_state + bits;
    turn ^= 1u;
  }

  if (num_symbols == 0) {
    return GCOMP_ERR_CORRUPT;
  }

  status = zstd_huf_complete_weights(weights, num_symbols, num_symbols_out);
  if (status != GCOMP_OK) {
    return status;
  }

  *bytes_read_out = compressed_size;

  return GCOMP_OK;
}

//
// Table Building
//

/**
 * @brief Build Huffman decoding table from weights.
 */
static gcomp_status_t zstd_huf_build_table_from_weights(const uint8_t * weights,
    unsigned num_symbols, zstd_huf_entry_t * table, size_t table_capacity,
    unsigned * max_bits_out) {
  if (!weights || !table || !max_bits_out) {
    return GCOMP_ERR_INVALID_ARG;
  }

  // Find max weight and calculate total weight
  unsigned max_weight = 0;
  uint32_t total_weight = 0;

  for (unsigned i = 0; i < num_symbols; i++) {
    if (weights[i] > max_weight) {
      max_weight = weights[i];
    }
    if (weights[i] > 0) {
      total_weight += 1U << (weights[i] - 1);
    }
  }

  if (max_weight > HUF_MAX_BITS) {
    return GCOMP_ERR_CORRUPT;
  }

  // Calculate max bits (table log)
  unsigned max_bits = 0;
  uint32_t power = 1;
  while (power < total_weight) {
    power <<= 1;
    max_bits++;
  }

  if (max_bits > HUF_MAX_BITS) {
    return GCOMP_ERR_CORRUPT;
  }

  size_t table_size = (size_t)1 << max_bits;
  if (table_capacity < table_size) {
    return GCOMP_ERR_LIMIT;
  }

  // RFC 8878 section 4.2.1.3: the decoding table is laid out in order of
  // INCREASING WEIGHT -- longest codes (weight 1) at the lowest indices,
  // shortest codes last -- and within one weight, by increasing symbol value.
  // A symbol of weight w owns 2^(w-1) consecutive slots.
  //
  // This is the reverse of the DEFLATE convention, where the shortest codes
  // take the lowest values.  Building the table the DEFLATE way, with the
  // encoder assigning codes to match, produces a self-consistent pair that
  // decodes our own output and scrambles everyone else's: the right symbols
  // in the wrong order.
  //
  // nb_bits[symbol] = max_bits + 1 - weight[symbol]; weight 0 = absent.
  uint32_t rank_count[HUF_MAX_BITS + 2] = {0};
  for (unsigned i = 0; i < num_symbols; i++) {
    if (weights[i] > 0) {
      rank_count[weights[i]]++;
    }
  }

  uint32_t rank_cursor[HUF_MAX_BITS + 2] = {0};
  uint32_t next_index = 0;
  for (unsigned w = 1; w <= max_bits; w++) {
    rank_cursor[w] = next_index;
    next_index += rank_count[w] << (w - 1);
  }

  if (next_index != table_size) {
    return GCOMP_ERR_CORRUPT;
  }

  for (unsigned symbol = 0; symbol < num_symbols; symbol++) {
    unsigned w = weights[symbol];
    if (w == 0) {
      continue;
    }

    unsigned nb_bits = max_bits + 1 - w;
    uint32_t length = 1U << (w - 1);
    uint32_t index = rank_cursor[w];
    rank_cursor[w] += length;

    if ((size_t)index + length > table_size) {
      return GCOMP_ERR_CORRUPT;
    }

    for (uint32_t j = 0; j < length; j++) {
      table[index + j].symbol = (uint8_t)symbol;
      table[index + j].nb_bits = (uint8_t)nb_bits;
    }
  }

  *max_bits_out = max_bits;
  return GCOMP_OK;
}

//
// Public API
//

gcomp_status_t zstd_huf_read_table(const uint8_t * src, size_t src_size,
    zstd_huf_entry_t * table, size_t table_capacity, unsigned * max_bits_out,
    size_t * bytes_read_out) {
  if (!src || !table || !max_bits_out || !bytes_read_out) {
    return GCOMP_ERR_INVALID_ARG;
  }

  if (src_size < 1) {
    return GCOMP_ERR_CORRUPT;
  }

  // Read header byte
  uint8_t header_byte = src[0];
  size_t header_consumed = 1;

  uint8_t weights[HUF_MAX_SYMBOL_VALUE + 1] = {0};
  unsigned num_symbols;
  size_t weights_size;
  gcomp_status_t status;

  if (header_byte >= HUF_WEIGHTS_COMPRESSED) {
    // Direct representation (header_byte >= 128)
    // Per RFC 8878: Number_Of_Symbols = header_byte - 127
    unsigned direct_num_symbols = header_byte - 127;
    if (src_size < 1 + (size_t)(direct_num_symbols + 1) / 2) {
      return GCOMP_ERR_CORRUPT;
    }

    status = zstd_huf_read_weights_direct(
        src + 1, direct_num_symbols, weights, &num_symbols, &weights_size);
  }
  else {
    // FSE-compressed weights (header_byte < 128)
    // Per RFC 8878: header_byte is the compressed size in bytes
    size_t compressed_size = header_byte;
    if (compressed_size == 0 || src_size < 1 + compressed_size) {
      return GCOMP_ERR_CORRUPT;
    }

    status = zstd_huf_read_weights_fse(src + 1, src_size - 1, compressed_size,
        weights, &num_symbols, &weights_size);
  }

  if (status != GCOMP_OK) {
    return status;
  }

  // Build decoding table from weights
  status = zstd_huf_build_table_from_weights(
      weights, num_symbols, table, table_capacity, max_bits_out);
  if (status != GCOMP_OK) {
    return status;
  }

  *bytes_read_out = header_consumed + weights_size;
  return GCOMP_OK;
}

gcomp_status_t zstd_huf_decode_1stream(const zstd_huf_entry_t * table,
    unsigned max_bits, const uint8_t * src, size_t src_size, uint8_t * dst,
    size_t dst_size, size_t * decoded_size_out) {
  if (!table || !src || !dst || !decoded_size_out) {
    return GCOMP_ERR_INVALID_ARG;
  }

  if (src_size == 0) {
    *decoded_size_out = 0;
    return GCOMP_OK;
  }

  zstd_huf_rev_reader_t br;
  gcomp_status_t status = zstd_huf_rev_reader_init(&br, src, src_size);
  if (status != GCOMP_OK) {
    return status;
  }

  size_t decoded = 0;
  uint32_t mask = (1U << max_bits) - 1;

  while (br.bit_pos >= (int64_t)max_bits && decoded < dst_size) {
    uint32_t val = zstd_huf_rev_reader_peek(&br, max_bits);
    val &= mask;

    const zstd_huf_entry_t * entry = &table[val];
    dst[decoded++] = entry->symbol;
    zstd_huf_rev_reader_consume(&br, entry->nb_bits);
  }

  // Handle remaining bits if any
  while (br.bit_pos > 0 && decoded < dst_size) {
    unsigned available = (unsigned)br.bit_pos;
    if (available > max_bits) {
      available = max_bits;
    }

    uint32_t val = zstd_huf_rev_reader_peek(&br, available);
    val <<= (max_bits - available);
    val &= mask;

    const zstd_huf_entry_t * entry = &table[val];
    if (entry->nb_bits <= available) {
      dst[decoded++] = entry->symbol;
      zstd_huf_rev_reader_consume(&br, entry->nb_bits);
    }
    else {
      break;
    }
  }

  *decoded_size_out = decoded;
  return GCOMP_OK;
}

gcomp_status_t zstd_huf_decode_4streams(const zstd_huf_entry_t * table,
    unsigned max_bits, const uint8_t * src, size_t src_size,
    const uint32_t * jump_table, uint8_t * dst, size_t dst_size,
    size_t * decoded_size_out) {
  if (!table || !src || !jump_table || !dst || !decoded_size_out) {
    return GCOMP_ERR_INVALID_ARG;
  }

  // RFC 8878 section 4.2.2: the Jump_Table is three 2-byte little-endian
  // fields holding the COMPRESSED SIZES of the first three streams; the
  // fourth stream's size is whatever is left.  Reading them as cumulative
  // start offsets -- which is what this did, matched by the same mistake in
  // the encoder -- parses our own output and nothing else.
  size_t stream1_size = jump_table[0];
  size_t stream2_size = jump_table[1];
  size_t stream3_size = jump_table[2];

  size_t heads = stream1_size + stream2_size + stream3_size;
  if (heads > src_size) {
    return GCOMP_ERR_CORRUPT;
  }
  size_t stream4_size = src_size - heads;

  size_t stream1_start = 0;
  size_t stream2_start = stream1_size;
  size_t stream3_start = stream2_start + stream2_size;
  size_t stream4_start = stream3_start + stream3_size;

  // Calculate expected output per stream (each stream decodes 1/4 of output)
  size_t per_stream = (dst_size + 3) / 4;

  // The first three streams must fit in what was declared, or the fourth's
  // share, dst_size - 3 * per_stream, wraps to nearly SIZE_MAX and it writes
  // until its bits run out. True of a dst_size of 1, 2 or 5.
  if (per_stream * 3 > dst_size) {
    return GCOMP_ERR_CORRUPT;
  }

  size_t decoded1, decoded2, decoded3, decoded4;
  gcomp_status_t status;

  // Decode stream 1
  status = zstd_huf_decode_1stream(table, max_bits, src + stream1_start,
      stream1_size, dst, per_stream, &decoded1);
  if (status != GCOMP_OK) {
    return status;
  }

  // Decode stream 2
  status = zstd_huf_decode_1stream(table, max_bits, src + stream2_start,
      stream2_size, dst + per_stream, per_stream, &decoded2);
  if (status != GCOMP_OK) {
    return status;
  }

  // Decode stream 3
  status = zstd_huf_decode_1stream(table, max_bits, src + stream3_start,
      stream3_size, dst + per_stream * 2, per_stream, &decoded3);
  if (status != GCOMP_OK) {
    return status;
  }

  // Decode stream 4
  status = zstd_huf_decode_1stream(table, max_bits, src + stream4_start,
      stream4_size, dst + per_stream * 3, dst_size - per_stream * 3, &decoded4);
  if (status != GCOMP_OK) {
    return status;
  }

  *decoded_size_out = decoded1 + decoded2 + decoded3 + decoded4;
  return GCOMP_OK;
}

//============================================================================
// Huffman Encoding
//============================================================================
//
// The Huffman encoder creates variable-length codes for literal bytes based
// on their frequency in the input. The encoding process is:
//
// 1. COUNT FREQUENCIES
//    Count occurrences of each byte value (0-255) in the literals.
//
// 2. BUILD CODE LENGTHS UNDER THE 11-BIT CAP
//    Zstd limits Huffman codes to 11 bits (RFC 8878 section 4.2.1), and a
//    skewed distribution wants longer ones.  The cap and the code are solved
//    together by the shared package-merge builder in
//    src/core/huffman_lengths.c, so there is no separate redistribution step:
//    redistributing after the fact is what this used to do, and it lengthened
//    the shortest code in the block -- the most frequent symbol -- which is
//    the most expensive symbol to lengthen.
//
// 4. GENERATE CANONICAL CODES
//    Sort symbols by (bit_length, symbol_value), then assign codes
//    sequentially. This canonical form allows compact representation
//    via weights rather than explicit tree structure.
//
// 5. CALCULATE WEIGHTS
//    Convert bit lengths to weights: weight = maxBits + 1 - nb_bits
//    Weight 0 means symbol is not present in the data.
//
// 6. WRITE WEIGHTS HEADER
//    For <= 127 symbols, use direct 4-bit representation:
//    - Header byte = num_symbols - 1 (< 128)
//    - Weights packed as nibbles: high nibble first
//
// 7. ENCODE LITERALS
//    Write each literal's Huffman code to a forward bitstream, then
//    add a marker bit (1) and reverse the byte order. The decoder
//    reads backwards, using the marker to find the start position.
//
// Example encoding:
//   Input:  "AAAAABBC"
//   Freqs:  A=5, B=2, C=1
//   Tree:   A gets 1-bit code (frequent), B and C get 2-bit codes
//   Codes:  A=0, B=10, C=11 (canonical assignment)
//   Bits:   0 0 0 0 0 10 10 11 [marker=1]
//   Output: Reversed bytes with marker at end
//
//============================================================================

/**
 * @brief Generate canonical Huffman codes from sorted symbols and depths.
 *
 * @param symbols Symbol array (sorted by depth, then by symbol)
 * @param depths Depth/bit-length for each symbol
 * @param num_symbols Number of symbols
 * @param table Output encoding table
 */
static void zstd_huf_generate_codes(const uint16_t * symbols,
    const uint8_t * depths, unsigned num_symbols,
    zstd_huf_enc_table_t * table) {
  if (num_symbols == 0) {
    table->max_bits = 0;
    table->num_symbols = 0;
    return;
  }

  // Find max depth
  unsigned max_depth = 0;
  for (unsigned i = 0; i < num_symbols; i++) {
    if (depths[i] > max_depth) {
      max_depth = depths[i];
    }
  }
  table->max_bits = max_depth;
  table->num_symbols = num_symbols;

  // Assign codes in the order RFC 8878 section 4.2.1.3 lays out the decoding
  // table: by increasing WEIGHT (w = max_bits + 1 - nb_bits), so the longest
  // codes take the lowest values, and by increasing symbol value within a
  // weight.  A symbol of weight w covers 2^(w-1) table slots, and its code is
  // the index of its first slot shifted down by (max_bits - nb_bits).
  //
  // The DEFLATE convention -- shortest codes lowest -- was used here before,
  // matched by a decoding table built the same way.  The pair round-tripped
  // and produced streams no other implementation could read.
  unsigned rank_count[HUF_MAX_BITS + 2] = {0};
  for (unsigned i = 0; i < num_symbols; i++) {
    if (depths[i] > 0) {
      rank_count[max_depth + 1 - depths[i]]++;
    }
  }

  uint32_t rank_cursor[HUF_MAX_BITS + 2] = {0};
  uint32_t next_index = 0;
  for (unsigned w = 1; w <= max_depth; w++) {
    rank_cursor[w] = next_index;
    next_index += rank_count[w] << (w - 1);
  }

  // Initialize all entries as unused
  for (unsigned i = 0; i < 256; i++) {
    table->symbols[i].code = 0;
    table->symbols[i].nb_bits = 0;
  }

  // symbols[] is sorted by (depth, symbol) ascending, so each depth occupies
  // one contiguous ascending run.  Weight order is depth order reversed, so
  // visit the runs from the deepest backwards while walking each run forwards
  // -- that yields increasing weight, and increasing symbol within a weight.
  unsigned group_end = num_symbols;
  while (group_end > 0) {
    uint8_t d = depths[group_end - 1];
    unsigned group_start = group_end;
    while (group_start > 0 && depths[group_start - 1] == d) {
      group_start--;
    }

    if (d > 0) {
      unsigned w = max_depth + 1 - d;
      for (unsigned k = group_start; k < group_end; k++) {
        uint32_t index = rank_cursor[w];
        rank_cursor[w] += 1U << (w - 1);
        table->symbols[symbols[k]].code = (uint16_t)(index >> (w - 1));
        table->symbols[symbols[k]].nb_bits = d;
      }
    }

    group_end = group_start;
  }

  // Calculate weights: weight = maxBits + 1 - nb_bits (0 if unused)
  for (unsigned i = 0; i < 256; i++) {
    if (table->symbols[i].nb_bits > 0) {
      table->weights[i] = (uint8_t)(max_depth + 1 - table->symbols[i].nb_bits);
    }
    else {
      table->weights[i] = 0;
    }
  }
}

gcomp_status_t zstd_huf_build_enc_table(const gcomp_allocator_t * alloc,
    const uint32_t * freq, zstd_huf_enc_table_t * table) {
  if (!freq || !table) {
    return GCOMP_ERR_INVALID_ARG;
  }

  // Clear table
  memset(table, 0, sizeof(*table));

  // The 11-bit cap of RFC 8878 section 4.2.1 is solved together with the
  // code, not applied to it afterwards.  See src/core/huffman_lengths.c.
  uint8_t lengths[256];
  gcomp_status_t status =
      gcomp_huffman_code_lengths(alloc, freq, 256, HUF_MAX_BITS, lengths);
  if (status != GCOMP_OK) {
    return status;
  }

  uint16_t symbols[256];
  uint8_t depths[256];
  unsigned num_symbols = 0;
  for (unsigned i = 0; i < 256; i++) {
    if (lengths[i] > 0) {
      symbols[num_symbols] = (uint16_t)i;
      depths[num_symbols] = lengths[i];
      num_symbols++;
    }
  }

  if (num_symbols == 0) {
    table->max_bits = 0;
    table->num_symbols = 0;
    return GCOMP_OK;
  }

  // Sort symbols by (depth, symbol) for canonical code generation
  for (unsigned i = 1; i < num_symbols; i++) {
    uint16_t sym = symbols[i];
    uint8_t depth = depths[i];
    unsigned j = i;
    while (j > 0 &&
        (depths[j - 1] > depth ||
            (depths[j - 1] == depth && symbols[j - 1] > sym))) {
      symbols[j] = symbols[j - 1];
      depths[j] = depths[j - 1];
      j--;
    }
    symbols[j] = sym;
    depths[j] = depth;
  }

  // Generate canonical codes
  zstd_huf_generate_codes(symbols, depths, num_symbols, table);

  return GCOMP_OK;
}

//
// FSE weight encoding: backward bit writer and helpers
//

#define HUF_FSE_WEIGHT_MAX_SYMBOL (HUF_MAX_BITS + 1) // 0..12
#define HUF_FSE_WEIGHT_TABLE_LOG 6
#define HUF_FSE_WEIGHT_TABLE_SIZE (1U << HUF_FSE_WEIGHT_TABLE_LOG)

typedef struct {
  uint8_t * buf;
  size_t buf_size;
  size_t byte_pos;
  uint64_t bit_container;
  unsigned bits_used;
  bool overflow;
} zstd_huf_fse_bw_t;

static void zstd_huf_fse_bw_init(
    zstd_huf_fse_bw_t * bw, uint8_t * buf, size_t buf_size) {
  bw->buf = buf;
  bw->buf_size = buf_size;
  bw->byte_pos = 0;
  bw->bit_container = 0;
  bw->bits_used = 0;
  bw->overflow = false;
}

static void zstd_huf_fse_bw_flush(zstd_huf_fse_bw_t * bw) {
  while (bw->bits_used >= 8) {
    if (bw->byte_pos >= bw->buf_size) {
      bw->overflow = true;
      return;
    }
    bw->buf[bw->byte_pos++] = (uint8_t)(bw->bit_container & 0xFF);
    bw->bit_container >>= 8;
    bw->bits_used -= 8;
  }
}

static void zstd_huf_fse_bw_add_bits(
    zstd_huf_fse_bw_t * bw, uint32_t value, unsigned nb_bits) {
  if (nb_bits == 0) {
    return;
  }
  if (bw->bits_used + nb_bits > 56) {
    zstd_huf_fse_bw_flush(bw);
  }
  bw->bit_container |= ((uint64_t)value << bw->bits_used);
  bw->bits_used += nb_bits;
}

static size_t zstd_huf_fse_bw_close(zstd_huf_fse_bw_t * bw) {
  bw->bit_container |= (1ULL << bw->bits_used);
  bw->bits_used++;
  unsigned bytes_needed = (bw->bits_used + 7) / 8;
  for (unsigned i = 0; i < bytes_needed; i++) {
    if (bw->byte_pos >= bw->buf_size) {
      bw->overflow = true;
      break;
    }
    bw->buf[bw->byte_pos++] = (uint8_t)(bw->bit_container & 0xFF);
    bw->bit_container >>= 8;
  }
  return bw->byte_pos;
}

static uint16_t zstd_huf_fse_find_state_for_symbol(
    const zstd_fse_entry_t * table, size_t table_size, uint8_t symbol) {
  for (size_t i = 0; i < table_size; i++) {
    if (table[i].symbol == symbol) {
      return (uint16_t)i;
    }
  }
  return 0;
}

static uint16_t zstd_huf_fse_find_encode_state(const zstd_fse_entry_t * table,
    size_t table_size, uint8_t symbol, uint16_t next_state, uint16_t * bits_out,
    uint8_t * nb_bits_out) {
  for (size_t i = 0; i < table_size; i++) {
    if (table[i].symbol != symbol) {
      continue;
    }
    uint16_t base = table[i].new_state;
    uint8_t nb_bits = table[i].nb_bits;
    uint16_t range = (uint16_t)(1U << nb_bits);
    if (next_state >= base && next_state < base + range) {
      *bits_out = (uint16_t)(next_state - base);
      *nb_bits_out = nb_bits;
      return (uint16_t)i;
    }
  }
  *bits_out = 0;
  *nb_bits_out = 0;
  return 0xFFFF;
}

/**
 * @brief Write Huffman weights using FSE compression (>127 symbols).
 *
 * Per RFC 8878: header_byte < 128 means FSE-compressed; header_byte =
 * compressed size in bytes. If compressed size would be >= 128, returns
 * GCOMP_ERR_LIMIT (caller may fall back to raw literals).
 */
static gcomp_status_t zstd_huf_write_weights_fse(
    const zstd_huf_enc_table_t * table, unsigned num_weights, uint8_t * output,
    size_t output_cap, size_t * output_len_out) {
  if (!table || !output || !output_len_out || num_weights < 2) {
    return GCOMP_ERR_INVALID_ARG;
  }

  // 1. Histogram the weight values (0..HUF_MAX_BITS).
  uint32_t counts[HUF_FSE_WEIGHT_MAX_SYMBOL + 1];
  memset(counts, 0, sizeof(counts));
  for (unsigned i = 0; i < num_weights; i++) {
    uint8_t w = table->weights[i];
    if (w > HUF_FSE_WEIGHT_MAX_SYMBOL) {
      return GCOMP_ERR_CORRUPT;
    }
    counts[w]++;
  }

  unsigned max_symbol = 0;
  unsigned distinct = 0;
  for (unsigned i = 0; i <= HUF_FSE_WEIGHT_MAX_SYMBOL; i++) {
    if (counts[i]) {
      max_symbol = i;
      distinct++;
    }
  }

  // A single distinct weight would give that symbol the whole table and a
  // zero-bit state transition, which the decoder cannot terminate on.  The
  // caller falls back; such an alphabet is degenerate anyway.
  if (distinct < 2) {
    return GCOMP_ERR_UNSUPPORTED;
  }

  // 2. Normalize.  RFC 8878 section 4.2.1.2 caps the weights' Accuracy_Log at
  // 6.  These are FSE normalized counts -- slots per symbol summing to the
  // table size -- not Huffman weights; normalizing them as 2^(n-1) shares, as
  // this did, produces a table description nothing can read.
  unsigned table_log = zstd_fse_optimal_table_log(
      HUF_FSE_WEIGHT_TABLE_LOG, num_weights, max_symbol);

  int16_t norm_counts[HUF_FSE_WEIGHT_MAX_SYMBOL + 2];
  memset(norm_counts, 0, sizeof(norm_counts));
  gcomp_status_t status = zstd_fse_normalize_counts(
      counts, max_symbol, num_weights, table_log, norm_counts);
  if (status != GCOMP_OK) {
    return status;
  }

  // 3. Table description, written after the header byte.
  if (output_cap < 2) {
    return GCOMP_ERR_LIMIT;
  }
  size_t header_size = 0;
  status = zstd_fse_write_table_header(output + 1, output_cap - 1, norm_counts,
      max_symbol, table_log, &header_size);
  if (status != GCOMP_OK) {
    return status;
  }

  // 4. Decoding table, which also drives the encoder's state search.
  zstd_fse_entry_t fse_table[HUF_FSE_WEIGHT_TABLE_SIZE];
  status = zstd_fse_build_table_from_norm(
      norm_counts, max_symbol, table_log, fse_table);
  if (status != GCOMP_OK) {
    return status;
  }
  const size_t table_size = (size_t)1 << table_log;

  // 5. Encode the weights backwards with TWO interleaved states, because that
  // is how section 4.2.1.2 says they are read: state 1 takes the even-indexed
  // weights, state 2 the odd ones.  A single state cannot be decoded by any
  // conformant reader.
  if (output_cap < 1 + header_size + 1) {
    return GCOMP_ERR_LIMIT;
  }
  zstd_huf_fse_bw_t bw;
  zstd_huf_fse_bw_init(
      &bw, output + 1 + header_size, output_cap - 1 - header_size);

  uint16_t state[2] = {0, 0};

  for (unsigned idx = num_weights; idx > 0; idx--) {
    unsigned i = idx - 1;
    unsigned c = i & 1u;
    uint8_t weight = table->weights[i];

    if (i + 2 >= num_weights) {
      // Last weight of this chain: the decoder reads no update for it, so the
      // encoder is free to pick any state carrying the symbol.
      state[c] = zstd_huf_fse_find_state_for_symbol(fse_table, table_size, weight);
    }
    else {
      uint16_t bits_out;
      uint8_t nb_bits_out;
      uint16_t prev = zstd_huf_fse_find_encode_state(
          fse_table, table_size, weight, state[c], &bits_out, &nb_bits_out);
      if (prev == 0xFFFF) {
        return GCOMP_ERR_CORRUPT;
      }
      state[c] = prev;
      zstd_huf_fse_bw_add_bits(&bw, bits_out, nb_bits_out);
    }
  }

  // The decoder reads state 1 first, so it is written last.
  zstd_huf_fse_bw_add_bits(&bw, state[1], table_log);
  zstd_huf_fse_bw_add_bits(&bw, state[0], table_log);

  size_t bitstream_size = zstd_huf_fse_bw_close(&bw);
  if (bw.overflow) {
    return GCOMP_ERR_LIMIT;
  }

  // 6. RFC 8878 section 4.2.1.1: the header byte is the compressed size of
  // what FOLLOWS it, and must stay below 128 to remain distinguishable from a
  // direct weight list.  It had counted itself, describing one byte too many.
  size_t described = header_size + bitstream_size;
  if (described >= HUF_WEIGHTS_COMPRESSED) {
    return GCOMP_ERR_LIMIT;
  }

  output[0] = (uint8_t)described;
  *output_len_out = 1 + described;
  return GCOMP_OK;
}

gcomp_status_t zstd_huf_write_weights(const zstd_huf_enc_table_t * table,
    uint8_t * output, size_t output_cap, size_t * output_len_out) {
  if (!table || !output || !output_len_out) {
    return GCOMP_ERR_INVALID_ARG;
  }

  // Find last non-zero weight (number of symbols - 1)
  unsigned last_symbol = 0;
  for (unsigned i = 0; i < 256; i++) {
    if (table->weights[i] > 0) {
      last_symbol = i;
    }
  }

  // RFC 8878 section 4.2.1.1: the final symbol's weight is deduced by the
  // decoder and must NOT be written.  num_weights counts every symbol in the
  // alphabet; num_explicit is what actually goes into the stream.
  unsigned num_weights = last_symbol + 1;
  unsigned num_explicit = num_weights - 1;

  // Per RFC 8878: direct mode uses header_byte >= 128, Number_Of_Symbols =
  // header_byte - 127. FSE mode uses header_byte < 128, header_byte =
  // compressed size.
  if (num_weights == 0) {
    // No symbols - shouldn't happen for valid data
    if (output_cap < 1) {
      return GCOMP_ERR_LIMIT;
    }
    output[0] = 0;
    *output_len_out = 1;
    return GCOMP_OK;
  }

  if (num_explicit == 0) {
    // A single-symbol alphabet has nothing to describe: its only weight is
    // the deduced one.  Such a literals section is written as RLE instead,
    // so refuse rather than emit a description with no weights in it.
    return GCOMP_ERR_UNSUPPORTED;
  }

  // The direct form can only name up to 128 symbols (headerByte = 127 + N must
  // stay in a byte), so a larger alphabet has to use the FSE form.  Where both
  // are possible, take whichever is smaller -- FSE usually wins once the
  // weight list is more than a few dozen entries.
  size_t direct_size = 1 + (((size_t)num_explicit + 1) / 2);
  bool direct_possible = (num_explicit <= 128);

  uint8_t fse_buf[HUF_MAX_SYMBOL_VALUE + 2];
  size_t fse_len = 0;
  bool fse_ok = false;

  if (zstd_huf_write_weights_fse(
          table, num_explicit, fse_buf, sizeof(fse_buf), &fse_len) == GCOMP_OK) {
    fse_ok = (!direct_possible || fse_len < direct_size);
  }

  if (fse_ok) {
    if (output_cap < fse_len) {
      return GCOMP_ERR_LIMIT;
    }
    memcpy(output, fse_buf, fse_len);
    *output_len_out = fse_len;
    return GCOMP_OK;
  }

  if (!direct_possible) {
    // Too many symbols for the direct form and the FSE form did not work:
    // the caller stores the literals instead.
    return GCOMP_ERR_UNSUPPORTED;
  }

  if (output_cap < direct_size) {
    return GCOMP_ERR_LIMIT;
  }

  // Direct representation: header_byte = 127 + Number_Of_Symbols
  output[0] = (uint8_t)(127 + num_explicit);

  // Write weights as 4-bit pairs (high nibble first)
  for (unsigned i = 0; i < num_explicit; i += 2) {
    uint8_t w0 = table->weights[i];
    uint8_t w1 = (i + 1 < num_explicit) ? table->weights[i + 1] : 0;
    output[1 + i / 2] = (uint8_t)((w0 << 4) | (w1 & 0x0F));
  }

  *output_len_out = direct_size;
  return GCOMP_OK;
}

gcomp_status_t zstd_huf_encode_1stream(const zstd_huf_enc_table_t * table,
    const uint8_t * literals, size_t literals_size, uint8_t * output,
    size_t output_cap, size_t * output_len_out) {
  if (!table || !output || !output_len_out) {
    return GCOMP_ERR_INVALID_ARG;
  }

  if (literals_size == 0 || !literals) {
    // Empty input: just write marker byte
    if (output_cap < 1) {
      return GCOMP_ERR_LIMIT;
    }
    output[0] = 0x01; // Single marker bit
    *output_len_out = 1;
    return GCOMP_OK;
  }

  // RFC 8878 section 4.2.2: a Huffman stream is consumed by a backward
  // reader, so the code for the FIRST literal has to end up at the TOP of
  // the bitstream.  The way to arrange that is to encode the literals from
  // last to first while writing bits forward -- not to encode them forward
  // and then reverse the bytes.  Byte reversal is not bit reversal: it moves
  // the stop bit to the front of the buffer, where no decoder looks for it,
  // and shuffles each code's bits across byte boundaries.  The stream this
  // produced was readable only by the matching defect in our own reader.

  // Estimate maximum output size (worst case: all symbols have max bits)
  size_t max_output = (literals_size * table->max_bits + 7) / 8 + 1;
  if (output_cap < max_output) {
    // May not be enough, but try anyway
  }

  // Bit buffer for encoding
  uint64_t bit_buffer = 0;
  unsigned bits_in_buffer = 0;
  size_t output_pos = 0;

  // Encode literals from the last to the first (see above).
  for (size_t i = literals_size; i-- > 0;) {
    uint8_t sym = literals[i];
    const zstd_huf_enc_entry_t * entry = &table->symbols[sym];

    if (entry->nb_bits == 0) {
      // Symbol not in table - shouldn't happen if table built from same data
      return GCOMP_ERR_CORRUPT;
    }

    // Add code bits to buffer (MSB first)
    bit_buffer |= (uint64_t)entry->code << bits_in_buffer;
    bits_in_buffer += entry->nb_bits;

    // Flush complete bytes
    while (bits_in_buffer >= 8) {
      if (output_pos >= output_cap) {
        return GCOMP_ERR_LIMIT;
      }
      output[output_pos++] = (uint8_t)(bit_buffer & 0xFF);
      bit_buffer >>= 8;
      bits_in_buffer -= 8;
    }
  }

  // Add the stop bit (1) above the last code written
  bit_buffer |= (1ULL << bits_in_buffer);
  bits_in_buffer++;

  // Flush remaining bits (pad with zeros on the high side)
  while (bits_in_buffer > 0) {
    if (output_pos >= output_cap) {
      return GCOMP_ERR_LIMIT;
    }
    output[output_pos++] = (uint8_t)(bit_buffer & 0xFF);
    bit_buffer >>= 8;
    if (bits_in_buffer >= 8) {
      bits_in_buffer -= 8;
    }
    else {
      bits_in_buffer = 0;
    }
  }

  *output_len_out = output_pos;
  return GCOMP_OK;
}

#define HUF_4STREAM_THRESHOLD 1024

gcomp_status_t zstd_huf_encode_4streams(const zstd_huf_enc_table_t * table,
    const uint8_t * literals, size_t literals_size, uint8_t * output,
    size_t output_cap, size_t * output_len_out) {
  if (!table || !output || !output_len_out) {
    return GCOMP_ERR_INVALID_ARG;
  }

  if (literals_size == 0 || !literals) {
    if (output_cap < 7) {
      return GCOMP_ERR_LIMIT;
    }
    // Empty: jump table (0,0,0) + one marker byte
    output[0] = 0;
    output[1] = 0;
    output[2] = 0;
    output[3] = 0;
    output[4] = 0;
    output[5] = 0;
    output[6] = 0x01;
    *output_len_out = 7;
    return GCOMP_OK;
  }

  // Split literals into 4 roughly equal segments (decoder expects 1/4 each)
  size_t per_stream = (literals_size + 3) / 4;
  size_t s0 = per_stream;
  size_t s1 = per_stream * 2;
  size_t s2 = per_stream * 3;
  if (s1 > literals_size) {
    s1 = literals_size;
  }
  if (s2 > literals_size) {
    s2 = literals_size;
  }
  // Segment boundaries: [0, s0), [s0, s1), [s1, s2), [s2, literals_size)
  size_t seg0_len = s0;
  size_t seg1_len = s1 - s0;
  size_t seg2_len = s2 - s1;
  size_t seg3_len = literals_size - s2;

  // Need at least 6 bytes for jump table
  if (output_cap < 6) {
    return GCOMP_ERR_LIMIT;
  }

  size_t pos = 6; // Reserve space for jump table

  size_t stream1_size, stream2_size, stream3_size, stream4_size;
  gcomp_status_t status;

  status = zstd_huf_encode_1stream(
      table, literals, seg0_len, output + pos, output_cap - pos, &stream1_size);
  if (status != GCOMP_OK) {
    return status;
  }
  pos += stream1_size;

  status = zstd_huf_encode_1stream(table, literals + s0, seg1_len, output + pos,
      output_cap - pos, &stream2_size);
  if (status != GCOMP_OK) {
    return status;
  }
  pos += stream2_size;

  status = zstd_huf_encode_1stream(table, literals + s1, seg2_len, output + pos,
      output_cap - pos, &stream3_size);
  if (status != GCOMP_OK) {
    return status;
  }
  pos += stream3_size;

  status = zstd_huf_encode_1stream(table, literals + s2, seg3_len, output + pos,
      output_cap - pos, &stream4_size);
  if (status != GCOMP_OK) {
    return status;
  }
  pos += stream4_size;

  // RFC 8878 section 4.2.2: the Jump_Table holds the compressed SIZES of the
  // first three streams, each as a 2-byte little-endian field.  A size that
  // does not fit in 16 bits cannot be described, so refuse rather than
  // truncate it into a stream no decoder can locate.
  if (stream1_size > 0xFFFFu || stream2_size > 0xFFFFu ||
      stream3_size > 0xFFFFu) {
    return GCOMP_ERR_LIMIT;
  }
  gcomp_write_le16(output + 0, (uint16_t)stream1_size);
  gcomp_write_le16(output + 2, (uint16_t)stream2_size);
  gcomp_write_le16(output + 4, (uint16_t)stream3_size);

  *output_len_out = pos;
  return GCOMP_OK;
}
