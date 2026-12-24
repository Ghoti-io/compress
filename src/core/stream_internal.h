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
 * @file stream_internal.h
 *
 * Internal definitions for stream structures.
 * This header is only included by method implementations, not by users.
 *
 * OVERVIEW
 * ========
 *
 * This header defines the internal structure of encoders and decoders. Method
 * implementations (e.g., deflate) include this header to:
 *
 * 1. Access the base encoder/decoder structures
 * 2. Set update/finish function pointers
 * 3. Store method-specific state in the method_state pointer
 * 4. Set error details when errors occur
 *
 * ERROR DETAIL MECHANISM
 * ======================
 *
 * Each encoder/decoder contains:
 * - last_error: The most recent error status (GCOMP_OK if no error)
 * - error_detail: A human-readable string describing the error context
 *
 * Method implementations should call gcomp_encoder_set_error() or
 * gcomp_decoder_set_error() when detecting errors. The set_error functions:
 *
 * 1. Store the status code in last_error
 * 2. Format the error message into error_detail using vsnprintf
 * 3. Return the status code for convenient chaining:
 *
 *    return gcomp_decoder_set_error(decoder, GCOMP_ERR_CORRUPT,
 *        "invalid block type %d at offset %zu", block_type, offset);
 *
 * Users query error details via the public API:
 * - gcomp_decoder_get_error() - returns last_error
 * - gcomp_decoder_get_error_detail() - returns error_detail string
 *
 * THREAD SAFETY
 * =============
 *
 * Encoders and decoders are NOT thread-safe. Each instance should only be
 * used by one thread at a time.
 */

#ifndef GHOTI_IO_GCOMP_SRC_CORE_STREAM_INTERNAL_H
#define GHOTI_IO_GCOMP_SRC_CORE_STREAM_INTERNAL_H

#include <ghoti.io/compress/macros.h>

#include <ghoti.io/compress/method.h>
#include <ghoti.io/compress/stream.h>
#include <stddef.h>

#include <ghoti.io/compress/errors.h>


#ifdef __cplusplus
extern "C" {
#endif

// Forward declarations
struct gcomp_buffer_s;

/**
 * @brief Encoder update function type
 */
typedef gcomp_status_t (*gcomp_encoder_update_fn_t)(
    gcomp_encoder_t * encoder, gcomp_buffer_t * input, gcomp_buffer_t * output);

/**
 * @brief Encoder finish function type
 */
typedef gcomp_status_t (*gcomp_encoder_finish_fn_t)(
    gcomp_encoder_t * encoder, gcomp_buffer_t * output);

/**
 * @brief Encoder flush function type
 *
 * Emits everything consumed so far without ending the stream.  See
 * gcomp_encoder_flush() for the contract a method must honour; the mode is
 * passed through unchanged.
 */
typedef gcomp_status_t (*gcomp_encoder_flush_fn_t)(
    gcomp_encoder_t * encoder, gcomp_buffer_t * output, gcomp_flush_t mode);

/**
 * @brief Encoder reset function type
 *
 * Resets the encoder to its initial state, allowing it to be reused for a new
 * compression stream without destroying and recreating it.
 */
typedef gcomp_status_t (*gcomp_encoder_reset_fn_t)(gcomp_encoder_t * encoder);

/**
 * @brief Decoder update function type
 */
typedef gcomp_status_t (*gcomp_decoder_update_fn_t)(
    gcomp_decoder_t * decoder, gcomp_buffer_t * input, gcomp_buffer_t * output);

/**
 * @brief Decoder finish function type
 */
typedef gcomp_status_t (*gcomp_decoder_finish_fn_t)(
    gcomp_decoder_t * decoder, gcomp_buffer_t * output);

/**
 * @brief Decoder reset function type
 *
 * Resets the decoder to its initial state, allowing it to be reused for a new
 * decompression stream without destroying and recreating it.
 */
typedef gcomp_status_t (*gcomp_decoder_reset_fn_t)(gcomp_decoder_t * decoder);

/**
 * @brief Decoder unconsumed-input function type
 *
 * Reports the input bytes the method took in an earlier call that belong
 * after the end of its stream, for ::gcomp_decoder_unconsumed(). Optional: a
 * method that hands every such byte back through `input->used` needs none.
 */
typedef size_t (*gcomp_decoder_unconsumed_fn_t)(
    const gcomp_decoder_t * decoder, const uint8_t ** out_bytes);

/**
 * @brief Maximum length for error detail strings
 *
 * This is a fixed-size buffer to avoid dynamic allocation in error paths.
 * 256 bytes is sufficient for typical error messages like:
 * "corrupt deflate stream at stage 'huffman_data' (output: 12345 bytes)"
 */
#define GCOMP_ERROR_DETAIL_MAX 256

/**
 * @brief Base encoder structure
 *
 * This structure contains the common fields for all encoder types. Method
 * implementations allocate their own extended structure with method_state
 * pointing to method-specific data.
 *
 * Lifecycle:
 * 1. gcomp_encoder_create() allocates this struct via the registry's allocator
 * 2. Method's create_encoder() sets up method_state, update_fn, finish_fn
 * 3. User calls update/finish via the public API
 * 4. gcomp_encoder_destroy() calls method's destroy_encoder, then frees struct
 *
 * Error handling:
 * - last_error is set by gcomp_encoder_set_error() when errors occur
 * - error_detail contains a human-readable description
 * - Both are initialized to zero/empty on creation
 */
struct gcomp_encoder_s {
  int flush_pending; ///< A flush ran out of output and has not completed.
  const gcomp_method_t * method;       ///< Method descriptor (immutable)
  gcomp_registry_t * registry;         ///< Registry for allocator access
  gcomp_options_t * options;           ///< User-provided options (may be NULL)
  void * method_state;                 ///< Method-specific encoder state
  gcomp_encoder_update_fn_t update_fn; ///< Method's update implementation
  gcomp_encoder_finish_fn_t finish_fn; ///< Method's finish implementation
  gcomp_encoder_flush_fn_t
      flush_fn; ///< Method's flush implementation (NULL = unsupported)
  gcomp_encoder_reset_fn_t
      reset_fn;              ///< Method's reset implementation (optional)
  gcomp_status_t last_error; ///< Last error status (GCOMP_OK if none)
  char error_detail[GCOMP_ERROR_DETAIL_MAX]; ///< Human-readable error context
};

/**
 * @brief Base decoder structure
 *
 * This structure contains the common fields for all decoder types. Method
 * implementations allocate their own extended structure with method_state
 * pointing to method-specific data.
 *
 * Lifecycle:
 * 1. gcomp_decoder_create() allocates this struct via the registry's allocator
 * 2. Method's create_decoder() sets up method_state, update_fn, finish_fn
 * 3. User calls update/finish via the public API
 * 4. gcomp_decoder_destroy() calls method's destroy_decoder, then frees struct
 *
 * Error handling:
 * - last_error is set by gcomp_decoder_set_error() when errors occur
 * - error_detail contains a human-readable description with context like
 *   the decoder stage, bytes processed, and specific validation failures
 * - Both are initialized to zero/empty on creation
 */
struct gcomp_decoder_s {
  const gcomp_method_t * method;       ///< Method descriptor (immutable)
  gcomp_registry_t * registry;         ///< Registry for allocator access
  gcomp_options_t * options;           ///< User-provided options (may be NULL)
  void * method_state;                 ///< Method-specific decoder state
  gcomp_decoder_update_fn_t update_fn; ///< Method's update implementation
  gcomp_decoder_finish_fn_t finish_fn; ///< Method's finish implementation
  gcomp_decoder_reset_fn_t
      reset_fn;              ///< Method's reset implementation (optional)
  gcomp_decoder_unconsumed_fn_t
      unconsumed_fn;         ///< Input kept past the stream's end (optional)
  gcomp_status_t last_error; ///< Last error status (GCOMP_OK if none)
  char error_detail[GCOMP_ERROR_DETAIL_MAX]; ///< Human-readable error context
};

/**
 * @brief Set error detail on encoder (internal use only)
 *
 * This function is called by method implementations to set error details.
 * It uses printf-style formatting.
 *
 * @param encoder The encoder
 * @param status The error status
 * @param fmt Printf-style format string
 * @param ... Format arguments
 * @return The status code (for convenient return chaining)
 */
GCOMP_INTERNAL_API gcomp_status_t gcomp_encoder_set_error(
    gcomp_encoder_t * encoder, gcomp_status_t status, const char * fmt, ...);

/**
 * @brief Set error detail on decoder (internal use only)
 *
 * This function is called by method implementations to set error details.
 * It uses printf-style formatting.
 *
 * @param decoder The decoder
 * @param status The error status
 * @param fmt Printf-style format string
 * @param ... Format arguments
 * @return The status code (for convenient return chaining)
 */
GCOMP_INTERNAL_API gcomp_status_t gcomp_decoder_set_error(
    gcomp_decoder_t * decoder, gcomp_status_t status, const char * fmt, ...);

/**
 * @brief Empty the registers a variadic function saves to its stack.
 *
 * On AArch64 a function taking `...` begins by writing q0 to q7 to its frame,
 * whatever it was called with, and after a copy they still hold the bytes it
 * moved last.  A decoder reports corrupt data just after copying some of it
 * out, so both set_error functions would leave those bytes on the stack.
 * x86-64 saves its vector registers only when a floating point argument is
 * passed, and needs nothing.
 */
static inline void gcomp_clear_variadic_registers(void) {
#if defined(__aarch64__) && defined(__GNUC__)
  __asm__ volatile("movi v0.2d, #0\n\tmovi v1.2d, #0\n\t"
                   "movi v2.2d, #0\n\tmovi v3.2d, #0\n\t"
                   "movi v4.2d, #0\n\tmovi v5.2d, #0\n\t"
                   "movi v6.2d, #0\n\tmovi v7.2d, #0"
      :
      :
      : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7");
#endif
}

// Every call goes through these.  The functions themselves are still there
// under their names, which is what their definitions spell out.
#undef gcomp_encoder_set_error
#define gcomp_encoder_set_error(...)                                           \
  (gcomp_clear_variadic_registers(),                                           \
      GHOTIIO_COMPRESS(gcomp_encoder_set_error)(__VA_ARGS__))
#undef gcomp_decoder_set_error
#define gcomp_decoder_set_error(...)                                           \
  (gcomp_clear_variadic_registers(),                                           \
      GHOTIIO_COMPRESS(gcomp_decoder_set_error)(__VA_ARGS__))

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCOMP_SRC_CORE_STREAM_INTERNAL_H
