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
 * @file lzw_decoder.c
 *
 * LZW decoder: streaming update/finish/reset. Parses bitstream with profile;
 * uses LZW core for dictionary and output; enforces output and expansion
 * limits.
 *
 * DESIGN NOTES
 * ============
 *
 * This decoder is designed for incremental streaming:
 *
 * - **Bit-level streaming:** LZW codes are packed densely. A read may end with
 *   a partially consumed byte; `lzw_bitreader_set_buffer()` advances the input
 *   window while preserving the reader's `bit_buffer`/`bit_count` so the next
 *   `update()` continues at the correct bit offset.
 *
 * - **Output backpressure:** A single LZW code can expand to a long string
 *   (up to the dictionary capacity). To avoid consuming input bits that cannot
 *   be written to the caller's output buffer, the decoder always decodes into a
 *   fixed pending buffer (`pending_buf`) and then copies as much as possible to
 *   the user's output. Remaining bytes stay pending for the next call, and no
 *   further code is read until they have all gone: pending_buf holds one
 *   string, so the next would overwrite them.
 *
 * - **EOI requirement:** `finish()` requires that the stream ended with an EOI
 *   code; otherwise it reports `GCOMP_ERR_CORRUPT`. This library does not
 *   define a container, so EOI is the method-level end-of-stream marker.
 */

#include <ghoti.io/compress/macros.h>
#include "../../core/alloc_internal.h"
#include "../../core/registry_internal.h"
#include "../../core/strutil_internal.h"
#include "lzw_internal.h"
#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/lzw.h>
#include <string.h>

#define LZW_FORMAT_DEFAULT LZW_FORMAT_GIF
// The width of a LITERAL code, not the width the stream opens at.  TIFF 6.0
// section 13 fixes its literals at 8 bits and its first code at 9; this is the
// 8.  It read 9 while the profile layer ignored the value and returned 9 for
// the opening width regardless, so the two errors cancelled and TIFF worked.
// Now that the profile derives from this, 9 here would open TIFF at 10 bits
// with CLEAR at 512.
#define LZW_LIT_WIDTH_GIF 8
#define LZW_LIT_WIDTH_TIFF 8
#define LZW_MAX_CODE_BITS_DEFAULT 12

gcomp_status_t lzw_decoder_init(gcomp_registry_t * registry,
    gcomp_options_t * options, gcomp_decoder_t * decoder) {
  if (!registry || !decoder) {
    if (decoder) {
      return gcomp_decoder_set_error(
          decoder, GCOMP_ERR_INVALID_ARG, "registry must be non-NULL");
    }
    return GCOMP_ERR_INVALID_ARG;
  }

  const gcomp_allocator_t * alloc = gcomp_registry_get_allocator(registry);
  lzw_decoder_state_t * state =
      gcomp_calloc(alloc, 1, sizeof(lzw_decoder_state_t));
  if (!state) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_MEMORY, "LZW decoder allocation failed");
  }

  state->allocator = alloc;

  const char * format_str = NULL;
  if (options &&
      gcomp_options_get_string(options, "lzw.format", &format_str) ==
          GCOMP_OK &&
      format_str) {
    gcomp_copy_cstr(state->format, sizeof(state->format), format_str);
  }
  else {
    gcomp_copy_cstr(state->format, sizeof(state->format), LZW_FORMAT_DEFAULT);
  }

  state->profile_id = lzw_profile_from_string(state->format);
  if (state->profile_id == LZW_PROFILE_UNKNOWN) {
    gcomp_free(alloc, state);
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_INVALID_ARG, "LZW format must be gif or tiff");
  }

  int early_change = 0;
  if (options &&
      gcomp_options_get_bool(options, "lzw.early_change", &early_change) ==
          GCOMP_OK) {
    state->early_change = early_change ? 1 : 0;
  }
  else {
    state->early_change = lzw_profile_early_change(state->profile_id);
  }

  uint64_t u64 = 0;
  if (options &&
      gcomp_options_get_uint64(options, "lzw.lit_width", &u64) == GCOMP_OK &&
      u64 != 0) {
    state->lit_width = u64;
  }
  else {
    state->lit_width = (strcmp(state->format, LZW_FORMAT_TIFF) == 0)
        ? LZW_LIT_WIDTH_TIFF
        : LZW_LIT_WIDTH_GIF;
  }

  if (options &&
      gcomp_options_get_uint64(options, "lzw.max_code_bits", &u64) ==
          GCOMP_OK) {
    state->max_code_bits = u64;
  }
  else {
    state->max_code_bits = LZW_MAX_CODE_BITS_DEFAULT;
  }

  // Defaults, then whatever the caller asked for instead.
  state->max_output_bytes = gcomp_limits_read_output_max(
      options, GCOMP_DEFAULT_MAX_OUTPUT_BYTES);
  state->max_memory_bytes = gcomp_limits_read_memory_max(
      options, GCOMP_DEFAULT_MAX_MEMORY_BYTES);
  state->max_expansion_ratio = gcomp_limits_read_expansion_ratio_max(
      options, GCOMP_LZW_MAX_EXPANSION_RATIO);

  unsigned max_bits = (unsigned)state->max_code_bits;
  if (max_bits == 0 || max_bits > LZW_CORE_MAX_CODE_BITS) {
    gcomp_free(alloc, state);
    return gcomp_decoder_set_error(decoder, GCOMP_ERR_INVALID_ARG,
        "LZW decoder max_code_bits must be 1..%u", LZW_CORE_MAX_CODE_BITS);
  }

  // Eight is the ceiling because a literal decodes to one byte: the code
  // table's append_char is a uint8_t, so a ninth bit of literal has nowhere
  // to go.  Two is the floor because GIF says so (89a 22).  Below two there is no room
  // for a dictionary at all.  Nothing checked this while the profile ignored
  // the value; now that CLEAR is 1 << lit_width, an unchecked width shifts by
  // whatever the caller passed.
  unsigned lit = (unsigned)state->lit_width;
  unsigned lit_ceiling = max_bits - 1u < 8u ? max_bits - 1u : 8u;
  if (lit < 2u || lit > lit_ceiling) {
    gcomp_free(alloc, state);
    return gcomp_decoder_set_error(decoder, GCOMP_ERR_INVALID_ARG,
        "LZW lit_width must be 2..%u", lit_ceiling);
  }
  state->clear_code = lzw_profile_clear_code(state->profile_id, lit);
  state->eoi_code = lzw_profile_eoi_code(state->profile_id, lit);
  state->current_bits = lzw_profile_initial_code_bits(state->profile_id, lit);
  state->pending_cap = (size_t)(1u << max_bits);

  state->mem_tracker.current_bytes = 0;
  gcomp_memory_track_alloc(&state->mem_tracker, sizeof(lzw_decoder_state_t));

  state->pending_buf = (uint8_t *)gcomp_malloc(alloc, state->pending_cap);
  if (!state->pending_buf) {
    gcomp_memory_track_free(&state->mem_tracker, sizeof(lzw_decoder_state_t));
    gcomp_free(alloc, state);
    return gcomp_decoder_set_error(decoder, GCOMP_ERR_MEMORY,
        "LZW decoder pending buffer allocation failed");
  }
  gcomp_memory_track_alloc(&state->mem_tracker, state->pending_cap);
  state->pending_off = 0;
  state->pending_len = 0;
  state->done = 0;

  gcomp_status_t s = lzw_core_decoder_init(
      &state->core, alloc, max_bits, state->clear_code, state->eoi_code);
  if (s != GCOMP_OK) {
    gcomp_memory_track_free(&state->mem_tracker, state->pending_cap);
    gcomp_memory_track_free(&state->mem_tracker, sizeof(lzw_decoder_state_t));
    gcomp_free(alloc, state->pending_buf);
    gcomp_free(alloc, state);
    return gcomp_decoder_set_error(decoder, s, "LZW decoder core init failed");
  }

  {
    uint32_t cap = state->core.capacity;
    size_t prefix_bytes = (size_t)cap * sizeof(uint16_t);
    size_t append_bytes = (size_t)cap * sizeof(uint8_t);
    size_t stack_bytes = (size_t)cap * sizeof(uint8_t);
    gcomp_memory_track_alloc(&state->mem_tracker, prefix_bytes);
    gcomp_memory_track_alloc(&state->mem_tracker, append_bytes);
    gcomp_memory_track_alloc(&state->mem_tracker, stack_bytes);
  }

  if (state->max_memory_bytes != 0) {
    gcomp_status_t lim =
        gcomp_memory_check_limit(&state->mem_tracker, state->max_memory_bytes);
    if (lim != GCOMP_OK) {
      // Both numbers the message reports are read out of `state`, which the
      // teardown below frees.  Take them first: reading them afterwards is a
      // use-after-free, and the tracked frees would in any case have brought
      // current_bytes back under the limit the message claims it exceeded.
      unsigned long long used =
          (unsigned long long)state->mem_tracker.current_bytes;
      unsigned long long limit = (unsigned long long)state->max_memory_bytes;
      uint32_t cap = state->core.capacity;
      size_t stack_bytes = (size_t)cap * sizeof(uint8_t);
      size_t append_bytes = (size_t)cap * sizeof(uint8_t);
      size_t prefix_bytes = (size_t)cap * sizeof(uint16_t);
      gcomp_memory_track_free(&state->mem_tracker, stack_bytes);
      gcomp_memory_track_free(&state->mem_tracker, append_bytes);
      gcomp_memory_track_free(&state->mem_tracker, prefix_bytes);
      lzw_core_decoder_destroy(&state->core);
      gcomp_memory_track_free(&state->mem_tracker, state->pending_cap);
      gcomp_memory_track_free(&state->mem_tracker, sizeof(lzw_decoder_state_t));
      gcomp_free(alloc, state->pending_buf);
      gcomp_free(alloc, state);
      return gcomp_decoder_set_error(decoder, GCOMP_ERR_LIMIT,
          "LZW decoder memory usage %llu exceeds limit %llu", used, limit);
    }
  }

  lzw_bitreader_init(
      &state->reader, NULL, 0, lzw_profile_bit_order(state->profile_id));

  decoder->method_state = state;
  return GCOMP_OK;
}

void lzw_decoder_destroy(gcomp_decoder_t * decoder) {
  if (!decoder || !decoder->method_state) {
    return;
  }

  lzw_decoder_state_t * state = (lzw_decoder_state_t *)decoder->method_state;
  uint32_t cap = state->core.capacity;
  gcomp_memory_track_free(&state->mem_tracker, (size_t)cap * sizeof(uint8_t));
  gcomp_memory_track_free(&state->mem_tracker, (size_t)cap * sizeof(uint8_t));
  gcomp_memory_track_free(&state->mem_tracker, (size_t)cap * sizeof(uint16_t));
  lzw_core_decoder_destroy(&state->core);
  if (state->pending_buf) {
    gcomp_memory_track_free(&state->mem_tracker, state->pending_cap);
    gcomp_free(state->allocator, state->pending_buf);
    state->pending_buf = NULL;
  }
  gcomp_memory_track_free(&state->mem_tracker, sizeof(lzw_decoder_state_t));
  const gcomp_allocator_t * alloc = state->allocator;
  gcomp_free(alloc, state);
  decoder->method_state = NULL;
}

/**
 * Copy pending bytes to output; check limits. Returns GCOMP_OK or
 * limit/corrupt.
 *
 * @param input_consumed Bytes of the stream consumed by the time this runs.
 *        Not `state->total_input_bytes`: that is only brought up to date when
 *        an update() returns, so inside the decode loop it lags by everything
 *        the current call has read, and the ratio check would be comparing
 *        this call's output against the previous calls' input.
 */
static gcomp_status_t flush_pending(lzw_decoder_state_t * state,
    gcomp_decoder_t * decoder, gcomp_buffer_t * output,
    uint64_t input_consumed) {
  if (state->pending_len == 0) {
    return GCOMP_OK;
  }
  size_t output_avail = output->size - output->used;
  size_t to_copy = state->pending_len;
  if (to_copy > output_avail) {
    to_copy = output_avail;
  }
  if (to_copy == 0) {
    return GCOMP_OK;
  }

  uint64_t new_total = state->total_output_bytes + (uint64_t)to_copy;
  if (state->max_output_bytes != 0) {
    gcomp_status_t lim =
        gcomp_limits_check_output((size_t)new_total, state->max_output_bytes);
    if (lim != GCOMP_OK) {
      return gcomp_decoder_set_error(
          decoder, GCOMP_ERR_LIMIT, "LZW decoder max output bytes exceeded");
    }
  }
  if (state->max_expansion_ratio != 0 && input_consumed > 0) {
    gcomp_status_t lim = gcomp_limits_check_expansion_ratio(
        input_consumed, new_total, state->max_expansion_ratio);
    if (lim != GCOMP_OK) {
      return gcomp_decoder_set_error(
          decoder, GCOMP_ERR_LIMIT, "LZW decoder expansion ratio exceeded");
    }
  }

  uint8_t * out_ptr = (uint8_t *)output->data + output->used;
  const uint8_t * src = state->pending_buf + state->pending_off;
  for (size_t i = 0; i < to_copy; i++) {
    out_ptr[i] = src[i];
  }
  output->used += to_copy;
  state->total_output_bytes += (uint64_t)to_copy;
  state->pending_off += to_copy;
  state->pending_len -= to_copy;
  return GCOMP_OK;
}

gcomp_status_t lzw_decoder_update(gcomp_decoder_t * decoder,
    gcomp_buffer_t * input, gcomp_buffer_t * output) {
  if (!decoder || !decoder->method_state) {
    return GCOMP_ERR_INVALID_ARG;
  }

  if (input->size > 0 && input->data == NULL) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_INVALID_ARG, "input->data is NULL but size > 0");
  }
  if (output->size > 0 && output->data == NULL) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_INVALID_ARG, "output->data is NULL but size > 0");
  }

  lzw_decoder_state_t * state = (lzw_decoder_state_t *)decoder->method_state;

  gcomp_status_t s =
      flush_pending(state, decoder, output, state->total_input_bytes);
  if (s != GCOMP_OK) {
    return s;
  }
  // A string longer than the windows it is delivered through can take several
  // calls to go.  Reading another code before it has would overwrite the rest.
  if (state->done || state->pending_len != 0) {
    return GCOMP_OK;
  }

  size_t input_avail = input->size - input->used;
  if (input_avail == 0) {
    return GCOMP_OK;
  }

  lzw_bitreader_set_buffer(
      &state->reader, (const uint8_t *)input->data + input->used, input_avail);

  for (;;) {
    uint32_t code = 0;
    const lzw_bitreader_t before = state->reader;
    gcomp_status_t r =
        lzw_bitreader_read_bits(&state->reader, state->current_bits, &code);
    if (r == GCOMP_ERR_LIMIT) {
      // The window ended part-way through a code.  That is where a caller
      // handing over input in pieces normally stops, so it is not an error:
      // break, consume what was read below, and continue when more arrives.
      // A stream that really has ended early is caught by
      // lzw_decoder_finish(), which requires an EOI.
      break;
    }
    if (r != GCOMP_OK) {
      input->used += state->reader.byte_pos;
      state->total_input_bytes += (uint64_t)state->reader.byte_pos;
      return gcomp_decoder_set_error(
          decoder, r, "LZW decoder invalid code width");
    }

    if (code == state->clear_code) {
      lzw_core_decoder_reset(&state->core, state->clear_code, state->eoi_code);
      state->current_bits = lzw_profile_initial_code_bits(
          state->profile_id, (unsigned)state->lit_width);
      continue;
    }
    if (code == state->eoi_code) {
      // The end code's last byte belongs to this stream, padding and all.
      lzw_bitreader_skip_padding(&state->reader);
      input->used += state->reader.byte_pos;
      state->total_input_bytes += (uint64_t)state->reader.byte_pos;
      state->done = 1;
      s = flush_pending(state, decoder, output,
          state->total_input_bytes + (uint64_t)state->reader.byte_pos);
      if (s != GCOMP_OK) {
        return s;
      }
      return GCOMP_OK;
    }

    // The output is full, and the loop came round only to look for the end
    // code: without that, a buffer of exactly the right size would be reported
    // as too small.  This code is data, so put it back for the next call.
    if (output->size == output->used) {
      state->reader = before;
      break;
    }

    size_t dec_len = 0;
    s = lzw_core_decoder_decode(
        &state->core, code, state->pending_buf, state->pending_cap, &dec_len);
    if (s == GCOMP_ERR_CORRUPT) {
      input->used += state->reader.byte_pos;
      state->total_input_bytes += (uint64_t)state->reader.byte_pos;
      return gcomp_decoder_set_error(
          decoder, GCOMP_ERR_CORRUPT, "LZW decoder invalid code or KwKwK");
    }
    if (s == GCOMP_ERR_LIMIT) {
      input->used += state->reader.byte_pos;
      state->total_input_bytes += (uint64_t)state->reader.byte_pos;
      return gcomp_decoder_set_error(
          decoder, GCOMP_ERR_LIMIT, "LZW decoder single code exceeds buffer");
    }
    state->pending_off = 0;
    state->pending_len = dec_len;

    if (state->max_output_bytes != 0) {
      uint64_t new_total = state->total_output_bytes + (uint64_t)dec_len;
      gcomp_status_t lim =
          gcomp_limits_check_output((size_t)new_total, state->max_output_bytes);
      if (lim != GCOMP_OK) {
        input->used += state->reader.byte_pos;
        state->total_input_bytes += (uint64_t)state->reader.byte_pos;
        return gcomp_decoder_set_error(
            decoder, GCOMP_ERR_LIMIT, "LZW decoder max output bytes exceeded");
      }
    }
    if (state->max_expansion_ratio != 0) {
      const uint64_t consumed =
          state->total_input_bytes + (uint64_t)state->reader.byte_pos;
      uint64_t new_total = state->total_output_bytes + (uint64_t)dec_len;
      gcomp_status_t lim = gcomp_limits_check_expansion_ratio(
          consumed, new_total, state->max_expansion_ratio);
      if (lim != GCOMP_OK) {
        input->used += state->reader.byte_pos;
        state->total_input_bytes += (uint64_t)state->reader.byte_pos;
        return gcomp_decoder_set_error(
            decoder, GCOMP_ERR_LIMIT, "LZW decoder expansion ratio exceeded");
      }
    }

    // should_increment_bits() asks whether the highest code that must still
    // be representable fits in current_bits.  For a decoder that is
    // next_code itself: the very next code may be next_code (the KwKwK
    // case), so it must be readable at the current width.
    if (lzw_profile_should_increment_bits(state->early_change,
            state->core.next_code, state->current_bits)) {
      if (state->current_bits < (unsigned)state->max_code_bits) {
        state->current_bits++;
      }
    }

    s = flush_pending(state, decoder, output,
        state->total_input_bytes + (uint64_t)state->reader.byte_pos);
    if (s != GCOMP_OK) {
      input->used += state->reader.byte_pos;
      state->total_input_bytes += (uint64_t)state->reader.byte_pos;
      return s;
    }
    if (state->pending_len != 0) {
      input->used += state->reader.byte_pos;
      state->total_input_bytes += (uint64_t)state->reader.byte_pos;
      return GCOMP_OK;
    }
  }

  input->used += state->reader.byte_pos;
  state->total_input_bytes += (uint64_t)state->reader.byte_pos;
  /* Flush any pending bytes when we run out of input (stream may continue
   * later) */
  s = flush_pending(state, decoder, output,
      state->total_input_bytes + (uint64_t)state->reader.byte_pos);
  if (s != GCOMP_OK) {
    return s;
  }
  return GCOMP_OK;
}

gcomp_status_t lzw_decoder_finish(
    gcomp_decoder_t * decoder, gcomp_buffer_t * output) {
  if (!decoder || !decoder->method_state) {
    return GCOMP_ERR_INVALID_ARG;
  }
  if (output->size > 0 && output->data == NULL) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_INVALID_ARG, "output->data is NULL but size > 0");
  }

  lzw_decoder_state_t * state = (lzw_decoder_state_t *)decoder->method_state;
  gcomp_status_t s =
      flush_pending(state, decoder, output, state->total_input_bytes);
  if (s != GCOMP_OK) {
    return s;
  }
  if (state->pending_len != 0) {
    return GCOMP_ERR_LIMIT;
  }
  if (!state->done) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_CORRUPT, "LZW decoder stream ended without EOI");
  }
  return GCOMP_OK;
}

gcomp_status_t lzw_decoder_reset(gcomp_decoder_t * decoder) {
  if (!decoder || !decoder->method_state) {
    return GCOMP_ERR_INVALID_ARG;
  }
  lzw_decoder_state_t * state = (lzw_decoder_state_t *)decoder->method_state;
  lzw_core_decoder_reset(&state->core, state->clear_code, state->eoi_code);
  state->current_bits = lzw_profile_initial_code_bits(
      state->profile_id, (unsigned)state->lit_width);
  state->pending_off = 0;
  state->pending_len = 0;
  state->done = 0;
  state->total_input_bytes = 0;
  state->total_output_bytes = 0;
  state->reader.bit_buffer = 0;
  state->reader.bit_count = 0;
  return GCOMP_OK;
}
