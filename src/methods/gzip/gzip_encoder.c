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
 * @file gzip_encoder.c
 *
 * Streaming gzip (RFC 1952) wrapper encoder for the Ghoti.io Compress library.
 *
 * ## Overview
 *
 * The gzip format wraps DEFLATE-compressed data with a header and trailer,
 * as specified in RFC 1952. This encoder delegates all actual compression
 * to the inner deflate encoder while handling the gzip-specific framing.
 *
 * ## Gzip Stream Structure (RFC 1952)
 *
 * ```
 * +---+---+---+---+--+--+--+--+---+---+=============+--+--+--+--+--+--+--+--+
 * |ID1|ID2|CM |FLG|   MTIME   |XFL|OS | ...BODY...  |   CRC32   |   ISIZE   |
 * +---+---+---+---+--+--+--+--+---+---+=============+--+--+--+--+--+--+--+--+
 * | 1 | 1 | 1 | 1 |     4     | 1 | 1 | compressed  |     4     |     4     |
 * |           10-byte header          | DEFLATE data|     8-byte trailer    |
 * ```
 *
 * Optional header fields follow the fixed header if corresponding FLG bits
 * are set: FEXTRA (extra field), FNAME (filename), FCOMMENT (comment),
 * FHCRC (header CRC16).
 *
 * ## State Machine
 *
 * ```
 *   HEADER ──> BODY ──> TRAILER ──> DONE
 *     │          │         │
 *     v          v         v
 *   (pause if output buffer full, resume on next call)
 * ```
 *
 * Transitions:
 *   - HEADER → BODY: when all header bytes written
 *   - BODY → TRAILER: when deflate finish() completes
 *   - TRAILER → DONE: when all 8 trailer bytes written
 *
 * The encoder can pause at any stage if the output buffer becomes full.
 * Call update/finish repeatedly until the stage reaches DONE.
 *
 * ## Data Flow
 *
 * 1. **Input** flows through the deflate encoder, producing compressed output
 * 2. **CRC32** is computed incrementally on the uncompressed input data
 * 3. **ISIZE** tracks the total uncompressed byte count (mod 2^32)
 * 4. On finish, the trailer contains the finalized CRC32 and ISIZE
 *
 * ## Options Processing
 *
 * Gzip-specific options (gzip.*) are processed here. All other options
 * (deflate.*, limits.*) are passed through to the inner deflate encoder.
 * See gzip_register.c for the complete option schema.
 */

#include <ghoti.io/compress/macros.h>
#include "../../core/alloc_internal.h"
#include "../../core/registry_internal.h"
#include "gzip_internal.h"

#include "../../core/wrapper_options.h"
#include <ghoti.io/compress/crc32.h>
#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/stream.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/**
 * Compute XFL (extra flags) byte based on deflate compression level.
 *
 * RFC 1952 Section 2.3.1 defines XFL values for gzip compressors:
 * - XFL = 2: compressor used maximum compression, slowest algorithm
 * - XFL = 4: compressor used fastest algorithm
 * - XFL = 0: other/unspecified
 *
 * This heuristic maps deflate compression levels (0-9) to XFL values
 * that help decompressors understand the expected compression characteristics.
 */
static uint8_t compute_xfl(int64_t level) {
  if (level <= 2) {
    return 4; // Fastest compression (levels 0-2)
  }
  else if (level >= 6) {
    return 2; // Maximum compression (levels 6-9)
  }
  else {
    return 0; // Default/balanced (levels 3-5)
  }
}

//
// Helper: Validate Latin-1 string encoding (RFC 1952 compliance)
//
// RFC 1952 requires FNAME and FCOMMENT to be ISO 8859-1 (Latin-1) encoded.
// Latin-1 allows all byte values 0x00-0xFF, but:
// - NUL (0x00) is used as a terminator
// - Control characters (0x00-0x1F except 0x09, 0x0A, 0x0D) are discouraged
//
// This function validates that:
// 1. The string contains no embedded NULs (handled by strlen naturally)
// 2. All bytes are valid (0x00-0xFF, which is always true for char*)
//
// Returns true if valid, false if invalid.
//
static bool validate_latin1_string(GCOMP_MAYBE_UNUSED(const char * str)) {
  // All byte values 0x00-0xFF are valid in Latin-1, so every C string
  // is valid. The only constraint is no embedded NULs, which strlen()
  // handles by stopping at the first NUL. We could add stricter validation
  // here (e.g., rejecting control characters) but RFC 1952 doesn't
  // strictly require it.
  return true;
}

//
// Helper: Read options into header_info
//
// Note on string validation (RFC 1952 compliance):
// - FNAME and FCOMMENT must be Latin-1 encoded (ISO 8859-1)
// - These fields cannot contain NUL bytes except as the terminator
// - Since we use C strings (null-terminated) via the options API,
//   any embedded NUL would naturally truncate the string at that point
// - The gzip format writer uses strlen() to determine the length,
//   so embedded NULs are inherently handled correctly
// - We validate strings are proper Latin-1 (currently permissive)
//

static gcomp_status_t read_encoder_options(const gcomp_options_t * options,
    gzip_header_info_t * info, uint8_t * xfl_out, int * has_explicit_xfl,
    uint8_t * header_flags_out, int * has_explicit_header_flags,
    gcomp_memory_tracker_t * mem_tracker, const gcomp_allocator_t * allocator) {
  gcomp_status_t status;
  uint64_t u64_val;
  int bool_val;
  const char * str_val;
  const void * bytes_val;
  size_t bytes_len;

  // Initialize defaults
  info->mtime = 0;
  info->os = GZIP_OS_UNKNOWN;
  info->xfl = 0;
  info->flg = 0;
  info->extra = NULL;
  info->extra_len = 0;
  info->name = NULL;
  info->comment = NULL;
  info->header_crc = 0;
  *xfl_out = 0;
  *has_explicit_xfl = 0;
  *header_flags_out = 0;
  *has_explicit_header_flags = 0;

  if (!options) {
    return GCOMP_OK;
  }

  // gzip.mtime
  status = gcomp_options_get_uint64(options, "gzip.mtime", &u64_val);
  if (status == GCOMP_OK) {
    info->mtime = (uint32_t)u64_val;
  }

  // gzip.os
  status = gcomp_options_get_uint64(options, "gzip.os", &u64_val);
  if (status == GCOMP_OK) {
    info->os = (uint8_t)u64_val;
  }

  // gzip.xfl (explicit)
  status = gcomp_options_get_uint64(options, "gzip.xfl", &u64_val);
  if (status == GCOMP_OK) {
    *xfl_out = (uint8_t)u64_val;
    *has_explicit_xfl = 1;
  }

  // gzip.header_flags (explicit)
  status = gcomp_options_get_uint64(options, "gzip.header_flags", &u64_val);
  if (status == GCOMP_OK) {
    *header_flags_out = (uint8_t)u64_val;
    *has_explicit_header_flags = 1;
  }

  // gzip.name
  status = gcomp_options_get_string(options, "gzip.name", &str_val);
  if (status == GCOMP_OK && str_val) {
    // Validate Latin-1 encoding (RFC 1952 compliance)
    if (!validate_latin1_string(str_val)) {
      return GCOMP_ERR_INVALID_ARG; // Invalid character encoding
    }
    size_t len = strlen(str_val);
    info->name = (char *)gcomp_malloc(allocator, len + 1);
    if (!info->name) {
      return GCOMP_ERR_MEMORY;
    }
    memcpy(info->name, str_val, len + 1);
    info->flg |= GZIP_FLG_FNAME;
    gcomp_memory_track_alloc(mem_tracker, len + 1);
  }

  // gzip.comment
  status = gcomp_options_get_string(options, "gzip.comment", &str_val);
  if (status == GCOMP_OK && str_val) {
    // Validate Latin-1 encoding (RFC 1952 compliance)
    if (!validate_latin1_string(str_val)) {
      gzip_header_info_free(info, allocator);
      return GCOMP_ERR_INVALID_ARG; // Invalid character encoding
    }
    size_t len = strlen(str_val);
    info->comment = (char *)gcomp_malloc(allocator, len + 1);
    if (!info->comment) {
      gzip_header_info_free(info, allocator);
      return GCOMP_ERR_MEMORY;
    }
    memcpy(info->comment, str_val, len + 1);
    info->flg |= GZIP_FLG_FCOMMENT;
    gcomp_memory_track_alloc(mem_tracker, len + 1);
  }

  // gzip.extra
  status =
      gcomp_options_get_bytes(options, "gzip.extra", &bytes_val, &bytes_len);
  if (status == GCOMP_OK && bytes_val && bytes_len > 0) {
    info->extra = (uint8_t *)gcomp_malloc(allocator, bytes_len);
    if (!info->extra) {
      gzip_header_info_free(info, allocator);
      return GCOMP_ERR_MEMORY;
    }
    memcpy(info->extra, bytes_val, bytes_len);
    info->extra_len = bytes_len;
    info->flg |= GZIP_FLG_FEXTRA;
    gcomp_memory_track_alloc(mem_tracker, bytes_len);
  }

  // gzip.header_crc
  status = gcomp_options_get_bool(options, "gzip.header_crc", &bool_val);
  if (status == GCOMP_OK && bool_val) {
    info->flg |= GZIP_FLG_FHCRC;
  }

  // gzip.text (FTEXT flag)
  status = gcomp_options_get_bool(options, "gzip.text", &bool_val);
  if (status == GCOMP_OK && bool_val) {
    info->flg |= GZIP_FLG_FTEXT;
  }

  //
  // Early header size validation
  //
  // The gzip header is built into a fixed-size buffer (GZIP_MAX_HEADER_BUFFER).
  // Rather than allocating strings and then discovering they don't fit when
  // gzip_write_header() is called, we validate the total size here to:
  //   1. Fail fast with a clear error before wasting memory
  //   2. Provide a specific error (GCOMP_ERR_LIMIT) rather than the generic
  //      GCOMP_ERR_INVALID_ARG from gzip_write_header()
  //
  // Header size calculation (mirrors gzip_write_header logic):
  //   - Fixed header: GZIP_HEADER_MIN_SIZE (10 bytes)
  //   - FEXTRA:       2 (XLEN field) + extra_len
  //   - FNAME:        strlen(name) + 1 (NUL terminator)
  //   - FCOMMENT:     strlen(comment) + 1 (NUL terminator)
  //   - FHCRC:        2 (CRC16)
  //
  {
    size_t required = GZIP_HEADER_MIN_SIZE;

    if (info->flg & GZIP_FLG_FEXTRA) {
      required += 2 + info->extra_len;
    }
    if (info->flg & GZIP_FLG_FNAME) {
      required += info->name ? strlen(info->name) + 1 : 1;
    }
    if (info->flg & GZIP_FLG_FCOMMENT) {
      required += info->comment ? strlen(info->comment) + 1 : 1;
    }
    if (info->flg & GZIP_FLG_FHCRC) {
      required += 2;
    }

    if (required > GZIP_MAX_HEADER_BUFFER) {
      // Header fields exceed the maximum buffer size. Free any allocated
      // memory and return a limit error. The caller will receive a clear
      // indication that the combined size of name/comment/extra is too large.
      gzip_header_info_free(info, allocator);
      return GCOMP_ERR_LIMIT;
    }
  }

  return GCOMP_OK;
}

//
// Encoder Init
//

gcomp_status_t gzip_encoder_init(gcomp_registry_t * registry,
    gcomp_options_t * options, gcomp_encoder_t * encoder) {
  if (!registry || !encoder) {
    return GCOMP_ERR_INVALID_ARG;
  }

  // Look up deflate method
  const gcomp_method_t * deflate_method =
      gcomp_registry_find(registry, "deflate");
  if (!deflate_method) {
    return gcomp_encoder_set_error(encoder, GCOMP_ERR_UNSUPPORTED,
        "gzip requires deflate method to be registered");
  }

  // Get allocator from registry
  const gcomp_allocator_t * alloc = gcomp_registry_get_allocator(registry);
  gcomp_status_t status = GCOMP_OK;
  const char * error_msg = NULL;
  gcomp_options_t * deflate_options = NULL;
  int header_info_initialized = 0;

  // Allocate state
  gzip_encoder_state_t * state = (gzip_encoder_state_t *)gcomp_calloc(
      alloc, 1, sizeof(gzip_encoder_state_t));
  if (!state) {
    return gcomp_encoder_set_error(
        encoder, GCOMP_ERR_MEMORY, "failed to allocate gzip encoder state");
  }

  // Store allocator for later use
  state->allocator = alloc;

  // Initialize memory tracker and track state allocation
  state->mem_tracker.current_bytes = 0;
  gcomp_memory_track_alloc(&state->mem_tracker, sizeof(gzip_encoder_state_t));
  state->max_memory_bytes =
      gcomp_limits_read_memory_max(options, GCOMP_DEFAULT_MAX_MEMORY_BYTES);

  // Read options and prepare header info
  uint8_t explicit_xfl;
  int has_explicit_xfl;
  uint8_t explicit_header_flags;
  int has_explicit_header_flags;
  status = read_encoder_options(options, &state->header_info, &explicit_xfl,
      &has_explicit_xfl, &explicit_header_flags, &has_explicit_header_flags,
      &state->mem_tracker, alloc);
  if (status != GCOMP_OK) {
    goto cleanup;
  }
  header_info_initialized = 1;

  // Apply explicit header_flags if provided
  // Note: Explicit header_flags is OR'd with flags required for provided
  // optional fields (name, comment, extra, header_crc) to ensure consistency.
  // If user wants complete control, they should not provide optional fields.
  if (has_explicit_header_flags) {
    // RFC 1952 reserves the top three bits, and a decoder must refuse a member
    // that sets one.
    if (explicit_header_flags & GZIP_FLG_RESERVED) {
      status = GCOMP_ERR_INVALID_ARG;
      error_msg = "gzip.header_flags sets reserved bits";
      goto cleanup;
    }
    state->header_info.flg |= explicit_header_flags;
  }

  // Extract pass-through options for deflate
  status = gcomp_clone_options_for_method(
      registry, "deflate", options, &deflate_options);
  if (status != GCOMP_OK) {
    goto cleanup;
  }

  // Create inner deflate encoder
  status = gcomp_encoder_create(
      registry, "deflate", deflate_options, &state->inner_encoder);
  if (deflate_options) {
    gcomp_options_destroy(deflate_options);
    deflate_options = NULL;
  }
  if (status != GCOMP_OK) {
    error_msg = "failed to create inner deflate encoder";
    goto cleanup;
  }

  // Compute XFL if not explicitly set
  if (!has_explicit_xfl) {
    int64_t level = 6; // Default
    if (options) {
      gcomp_options_get_int64(options, "deflate.level", &level);
    }
    state->header_info.xfl = compute_xfl(level);
  }
  else {
    state->header_info.xfl = explicit_xfl;
  }

  // Build header
  status = gzip_write_header(&state->header_info, state->header_buf,
      sizeof(state->header_buf), &state->header_len);
  if (status != GCOMP_OK) {
    error_msg = "failed to build gzip header";
    goto cleanup;
  }

  // Initialize state
  state->crc32 = GCOMP_CRC32_INIT;
  state->isize = 0;
  state->stage = GZIP_ENC_STAGE_HEADER;
  state->finishing = 0;
  state->header_pos = 0;
  state->trailer_pos = 0;

  // Success path
  encoder->method_state = state;
  return GCOMP_OK;

cleanup:
  // Clean up all resources on error
  if (deflate_options) {
    gcomp_options_destroy(deflate_options);
  }
  if (state->inner_encoder) {
    gcomp_encoder_destroy(state->inner_encoder);
  }
  if (header_info_initialized) {
    gzip_header_info_free(&state->header_info, alloc);
  }
  gcomp_free(alloc, state);
  if (error_msg) {
    return gcomp_encoder_set_error(encoder, status, error_msg);
  }
  return status;
}

//
// Encoder Update
//

gcomp_status_t gzip_encoder_update(gcomp_encoder_t * encoder,
    gcomp_buffer_t * input, gcomp_buffer_t * output) {
  if (!encoder || !encoder->method_state || !input || !output) {
    return GCOMP_ERR_INVALID_ARG;
  }
  // Check data pointers if size > 0
  if ((input->size > 0 && !input->data) ||
      (output->size > 0 && !output->data)) {
    return GCOMP_ERR_INVALID_ARG;
  }

  gzip_encoder_state_t * state = (gzip_encoder_state_t *)encoder->method_state;
  gcomp_status_t status;

  if (state->finishing && state->stage != GZIP_ENC_STAGE_DONE) {
    return gcomp_encoder_set_error(encoder, GCOMP_ERR_INVALID_ARG,
        "gzip encoder update after finish");
  }

  // HEADER stage: write header bytes
  uint8_t * output_data = (uint8_t *)output->data;
  if (state->stage == GZIP_ENC_STAGE_HEADER) {
    size_t avail_out = output->size - output->used;
    size_t header_remaining = state->header_len - state->header_pos;
    size_t to_write =
        (avail_out < header_remaining) ? avail_out : header_remaining;

    if (to_write > 0) {
      memcpy(output_data + output->used, state->header_buf + state->header_pos,
          to_write);
      output->used += to_write;
      state->header_pos += to_write;
    }

    if (state->header_pos >= state->header_len) {
      state->stage = GZIP_ENC_STAGE_BODY;
    }

    // If output buffer is full, return and let caller provide more space
    if (output->used >= output->size) {
      return GCOMP_OK;
    }
  }

  // BODY stage: pass through deflate, tracking CRC32/ISIZE
  if (state->stage == GZIP_ENC_STAGE_BODY) {
    // Track input bytes for CRC32/ISIZE before calling deflate
    size_t input_before = input->used;

    status = gcomp_encoder_update(state->inner_encoder, input, output);
    if (status != GCOMP_OK) {
      return gcomp_encoder_set_error(encoder, status,
          "deflate encoder update failed: %s",
          gcomp_encoder_get_error_detail(state->inner_encoder));
    }

    // Update CRC32 and ISIZE with consumed input
    size_t consumed = input->used - input_before;
    if (consumed > 0) {
      const uint8_t * input_data = (const uint8_t *)input->data;
      state->crc32 =
          gcomp_crc32_update(state->crc32, input_data + input_before, consumed);
      state->isize += (uint32_t)consumed;
    }
  }

  return GCOMP_OK;
}

//
// Encoder Flush
//

gcomp_status_t gzip_encoder_flush(gcomp_encoder_t * encoder,
    gcomp_buffer_t * output, gcomp_flush_t mode) {
  if (!encoder || !encoder->method_state || !output) {
    return GCOMP_ERR_INVALID_ARG;
  }
  if (output->size > 0 && !output->data) {
    return GCOMP_ERR_INVALID_ARG;
  }

  gzip_encoder_state_t * state = (gzip_encoder_state_t *)encoder->method_state;

  if (state->finishing) {
    return gcomp_encoder_set_error(encoder, GCOMP_ERR_INVALID_ARG,
        "gzip encoder cannot flush after finish");
  }

  // The gzip header comes before any deflate data, so a flush before the
  // first byte of input still has this much to hand over.
  if (state->stage == GZIP_ENC_STAGE_HEADER) {
    uint8_t * output_data = (uint8_t *)output->data;
    size_t avail_out = output->size - output->used;
    size_t header_remaining = state->header_len - state->header_pos;
    size_t to_write =
        (avail_out < header_remaining) ? avail_out : header_remaining;
    if (to_write > 0) {
      memcpy(output_data + output->used, state->header_buf + state->header_pos,
          to_write);
      output->used += to_write;
      state->header_pos += to_write;
    }
    if (state->header_pos < state->header_len) {
      return GCOMP_ERR_LIMIT;
    }
    state->stage = GZIP_ENC_STAGE_BODY;
  }

  // Nothing gzip-specific to do for the body.  A gzip member is a header, a
  // deflate stream and a trailer; flushing it is flushing the deflate stream,
  // and the CRC-32 and ISIZE are accumulated in update() as input arrives, so
  // they are already correct for everything the flush is about to emit.
  gcomp_status_t status =
      gcomp_encoder_flush(state->inner_encoder, output, mode);
  if (status == GCOMP_ERR_LIMIT) {
    return GCOMP_ERR_LIMIT; // Caller drains and calls again.
  }
  if (status != GCOMP_OK) {
    return gcomp_encoder_set_error(encoder, status,
        "deflate encoder flush failed: %s",
        gcomp_encoder_get_error_detail(state->inner_encoder));
  }
  return GCOMP_OK;
}

//
// Encoder Finish
//

gcomp_status_t gzip_encoder_finish(
    gcomp_encoder_t * encoder, gcomp_buffer_t * output) {
  if (!encoder || !encoder->method_state || !output) {
    return GCOMP_ERR_INVALID_ARG;
  }

  gzip_encoder_state_t * state = (gzip_encoder_state_t *)encoder->method_state;
  gcomp_status_t status;
  uint8_t * output_data = (uint8_t *)output->data;

  state->finishing = 1;

  // If still in HEADER stage with remaining header bytes
  if (state->stage == GZIP_ENC_STAGE_HEADER) {
    size_t avail_out = output->size - output->used;
    size_t header_remaining = state->header_len - state->header_pos;
    size_t to_write =
        (avail_out < header_remaining) ? avail_out : header_remaining;

    if (to_write > 0) {
      memcpy(output_data + output->used, state->header_buf + state->header_pos,
          to_write);
      output->used += to_write;
      state->header_pos += to_write;
    }

    if (state->header_pos >= state->header_len) {
      state->stage = GZIP_ENC_STAGE_BODY;
    }
    else {
      // Part of the header is still unwritten.  GCOMP_ERR_LIMIT, not
      // GCOMP_OK: gcomp_encoder_finish() reserves GCOMP_OK for a complete
      // stream, and a caller following the documented loop stops at the first
      // GCOMP_OK it sees.  Saying OK here ends that loop with the stream
      // half-written.
      return GCOMP_ERR_LIMIT;
    }
  }

  // BODY stage: finish deflate
  if (state->stage == GZIP_ENC_STAGE_BODY) {
    status = gcomp_encoder_finish(state->inner_encoder, output);
    if (status == GCOMP_ERR_LIMIT) {
      // Deflate has more to deliver.  This is not a failure -- it is the
      // contract -- so it is passed straight back without an error message,
      // and the stage stays at BODY so the next call resumes the same place.
      return GCOMP_ERR_LIMIT;
    }
    if (status != GCOMP_OK) {
      return gcomp_encoder_set_error(encoder, status,
          "deflate encoder finish failed: %s",
          gcomp_encoder_get_error_detail(state->inner_encoder));
    }

    // GCOMP_OK from deflate's finish means the deflate stream is complete,
    // so the trailer can be built and the CRC32 finalized.
    state->stage = GZIP_ENC_STAGE_TRAILER;

    // Build trailer
    uint32_t final_crc = gcomp_crc32_finalize(state->crc32);
    gzip_write_trailer(final_crc, state->isize, state->trailer_buf);
    state->trailer_pos = 0;
  }

  // TRAILER stage: write trailer
  if (state->stage == GZIP_ENC_STAGE_TRAILER) {
    size_t avail_out = output->size - output->used;
    size_t trailer_remaining = GZIP_TRAILER_SIZE - state->trailer_pos;
    size_t to_write =
        (avail_out < trailer_remaining) ? avail_out : trailer_remaining;

    if (to_write > 0) {
      memcpy(output_data + output->used,
          state->trailer_buf + state->trailer_pos, to_write);
      output->used += to_write;
      state->trailer_pos += to_write;
    }

    if (state->trailer_pos >= GZIP_TRAILER_SIZE) {
      state->stage = GZIP_ENC_STAGE_DONE;
    }
    else {
      // Part of the eight byte trailer is still unwritten.  Same reason as
      // the header above, and this is the one that bit: a caller whose output
      // buffer happened to run out partway through the CRC32 or ISIZE was
      // told the stream was complete and stopped, leaving a gzip stream that
      // no decoder will accept.
      return GCOMP_ERR_LIMIT;
    }
  }

  // DONE stage
  if (state->stage == GZIP_ENC_STAGE_DONE) {
    return GCOMP_OK;
  }

  return GCOMP_OK;
}

//
// Encoder Reset
//

gcomp_status_t gzip_encoder_reset(gcomp_encoder_t * encoder) {
  if (!encoder || !encoder->method_state) {
    return GCOMP_ERR_INVALID_ARG;
  }

  gzip_encoder_state_t * state = (gzip_encoder_state_t *)encoder->method_state;

  // Reset inner deflate encoder
  gcomp_status_t status = gcomp_encoder_reset(state->inner_encoder);
  if (status != GCOMP_OK) {
    return status;
  }

  // Reset gzip state
  state->crc32 = GCOMP_CRC32_INIT;
  state->isize = 0;
  state->stage = GZIP_ENC_STAGE_HEADER;
  state->finishing = 0;
  state->header_pos = 0;
  state->trailer_pos = 0;

  // Clear error state
  encoder->last_error = GCOMP_OK;
  encoder->error_detail[0] = '\0';

  return GCOMP_OK;
}

//
// Encoder Destroy
//

void gzip_encoder_destroy(gcomp_encoder_t * encoder) {
  if (!encoder || !encoder->method_state) {
    return;
  }

  gzip_encoder_state_t * state = (gzip_encoder_state_t *)encoder->method_state;
  const gcomp_allocator_t * alloc = state->allocator;

  // Destroy inner encoder
  if (state->inner_encoder) {
    gcomp_encoder_destroy(state->inner_encoder);
    state->inner_encoder = NULL;
  }

  // Track frees for header info allocations
  if (state->header_info.name) {
    gcomp_memory_track_free(
        &state->mem_tracker, strlen(state->header_info.name) + 1);
  }
  if (state->header_info.comment) {
    gcomp_memory_track_free(
        &state->mem_tracker, strlen(state->header_info.comment) + 1);
  }
  if (state->header_info.extra) {
    gcomp_memory_track_free(&state->mem_tracker, state->header_info.extra_len);
  }

  gzip_header_info_free(&state->header_info, state->allocator);

  // Track state free
  gcomp_memory_track_free(&state->mem_tracker, sizeof(gzip_encoder_state_t));

  // Free state using allocator
  gcomp_free(alloc, state);
  encoder->method_state = NULL;
}
