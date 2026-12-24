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
 * @file stream.h
 *
 * Streaming compression and decompression API for the Ghoti.io Compress
 * library.
 */

#ifndef GHOTI_IO_GCOMP_STREAM_H
#define GHOTI_IO_GCOMP_STREAM_H

#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/macros.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <stddef.h>


#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Forward declarations
 */
typedef struct gcomp_encoder_s gcomp_encoder_t;
typedef struct gcomp_decoder_s gcomp_decoder_t;

/**
 * @brief Buffer structure for input/output operations
 */
typedef struct {
  const void * data; ///< Pointer to data
  size_t size;       ///< Size of data in bytes
  size_t used;       ///< Number of bytes consumed/produced
} gcomp_buffer_t;

/**
 * @brief Read callback function type
 *
 * Callback function for reading input data. This function is called by the
 * library when it needs more input data.
 *
 * @param ctx User-provided context pointer
 * @param dst Buffer to read into
 * @param cap Capacity of buffer in bytes
 * @param out_n Output parameter for number of bytes actually read
 *              (0 indicates EOF)
 * @return Status code. GCOMP_OK on success, GCOMP_ERR_IO on I/O error,
 *         other errors as appropriate
 */
typedef gcomp_status_t (*gcomp_read_cb)(
    void * ctx, uint8_t * dst, size_t cap, size_t * out_n);

/**
 * @brief Write callback function type
 *
 * Callback function for writing output data. This function is called by the
 * library when it has output data to write.
 *
 * @param ctx User-provided context pointer
 * @param src Buffer to write from
 * @param n Number of bytes to write
 * @param out_n Output parameter for number of bytes actually written
 * @return Status code. GCOMP_OK on success, GCOMP_ERR_IO on I/O error,
 *         other errors as appropriate
 */
typedef gcomp_status_t (*gcomp_write_cb)(
    void * ctx, const uint8_t * src, size_t n, size_t * out_n);

/**
 * @brief Create an encoder
 *
 * Creates a streaming encoder for the specified compression method.
 *
 * @param registry The registry to use
 * @param method_name The name of the compression method (e.g., "zstd")
 * @param options Configuration options (can be NULL for defaults). What is
 *                needed from them is copied: they may be changed or destroyed
 *                once this returns.
 * @param encoder_out Output parameter for the created encoder
 * @return Status code
 */
GCOMP_API gcomp_status_t gcomp_encoder_create(gcomp_registry_t * registry,
    const char * method_name, gcomp_options_t * options,
    gcomp_encoder_t ** encoder_out);

/**
 * @brief Create a decoder
 *
 * Creates a streaming decoder for the specified compression method.
 *
 * @param registry The registry to use
 * @param method_name The name of the compression method (e.g., "gzip")
 * @param options Configuration options (can be NULL for defaults). What is
 *                needed from them is copied: they may be changed or destroyed
 *                once this returns.
 * @param decoder_out Output parameter for the created decoder
 * @return Status code
 */
GCOMP_API gcomp_status_t gcomp_decoder_create(gcomp_registry_t * registry,
    const char * method_name, gcomp_options_t * options,
    gcomp_decoder_t ** decoder_out);

/**
 * @brief Update encoder with input data
 *
 * Processes input data and produces compressed output. This function
 * may be called multiple times with partial input. It may produce zero
 * output on some calls (buffering internally).
 *
 * @param encoder The encoder
 * @param input Input buffer
 * @param output Output buffer
 * @return Status code
 */
GCOMP_API gcomp_status_t gcomp_encoder_update(
    gcomp_encoder_t * encoder, gcomp_buffer_t * input, gcomp_buffer_t * output);

/**
 * @brief Finish encoding
 *
 * Finalizes the compression stream, flushes any pending output, and
 * emits trailers (if applicable). From the first call on, whether or not the
 * end has all been written, gcomp_encoder_update() and gcomp_encoder_flush()
 * return GCOMP_ERR_INVALID_ARG and take and write nothing, until the encoder
 * is reset. (A flush of an encoder that cannot flush returns
 * GCOMP_ERR_UNSUPPORTED, as ever.) The refusal leaves the stream as it was, so
 * finishing can go on.
 *
 * Idempotent: once finish returns GCOMP_OK (stream complete), subsequent
 * finish calls are safe and return GCOMP_OK without writing output again
 * and without leaking or double-freeing.
 *
 * ## Output buffer too small
 *
 * If @p output cannot hold everything that remains, finish writes what fits
 * and returns `GCOMP_ERR_LIMIT`. Drain the buffer and call finish again;
 * repeat until it returns `GCOMP_OK`. `GCOMP_OK` is reserved for a complete
 * stream, so treating `GCOMP_ERR_LIMIT` as fatal - or stopping at the first
 * call that produced no output - truncates the result.
 *
 * @code
 * for (;;) {
 *   gcomp_buffer_t out = {buf, sizeof(buf), 0};
 *   gcomp_status_t s = gcomp_encoder_finish(encoder, &out);
 *   write_out(buf, out.used);
 *   if (s == GCOMP_OK) break;
 *   if (s != GCOMP_ERR_LIMIT) return s;
 * }
 * @endcode
 *
 * @param encoder The encoder
 * @param output Output buffer
 * @return GCOMP_OK when the stream is complete, GCOMP_ERR_LIMIT when more
 *         output space is needed, otherwise an error code
 */
GCOMP_API gcomp_status_t gcomp_encoder_finish(
    gcomp_encoder_t * encoder, gcomp_buffer_t * output);

/**
 * @brief What a flush should leave behind.
 *
 * Both modes guarantee the same thing about the *data*: once the flush
 * completes, everything the encoder has consumed can be decoded from the
 * bytes it has handed over.  They differ in what the encoder keeps.
 */
typedef enum {
  /**
   * @brief Deliver everything consumed so far; keep the compression history.
   *
   * The encoder may still match against data written before the flush, so
   * this costs as little ratio as the format allows.  Use it to hand a
   * complete message to a peer: a request/response protocol, a log line, a
   * frame on a socket.
   *
   * This is the flush people mean when they say "flush", and it corresponds
   * to zlib's `Z_SYNC_FLUSH`.
   */
  GCOMP_FLUSH_SYNC = 0,

  /**
   * @brief As @ref GCOMP_FLUSH_SYNC, and forget everything before this point.
   *
   * Nothing written after the flush refers to anything written before it, so
   * a decoder that loses or mangles an earlier part of the stream can pick up
   * again here instead of being lost for good.  That costs ratio -- the next
   * bytes start from an empty history, as if the stream began there.
   *
   * Corresponds to zlib's `Z_FULL_FLUSH`.  It is not a promise that a fresh
   * decoder can start reading at this offset: formats with a header still
   * need their header.
   */
  GCOMP_FLUSH_FULL = 1,
} gcomp_flush_t;

/**
 * @brief Emit everything consumed so far, without ending the stream.
 *
 * After this returns `GCOMP_OK`, a decoder given the bytes produced so far
 * will produce every byte the encoder has consumed so far.  The stream is not
 * finished: keep calling @ref gcomp_encoder_update, and end it with
 * @ref gcomp_encoder_finish as usual.
 *
 * This is what makes the library usable for framing -- a protocol message, a
 * log record, a chunk on a socket -- where the peer has to see the data
 * before the sender has anything more to say.  Without it, an encoder may
 * hold data indefinitely waiting for a full block.
 *
 * ## Cost
 *
 * A flush ends a block early and pads to a byte boundary, so flushing often
 * compresses worse than not flushing -- a flush every few bytes can make the
 * output larger than the input.  Flush at message boundaries, not per write.
 * @ref GCOMP_FLUSH_FULL costs more again, because it drops the history.
 *
 * ## Output buffer too small
 *
 * Exactly the contract @ref gcomp_encoder_finish uses: if @p output cannot
 * hold everything, flush writes what fits and returns `GCOMP_ERR_LIMIT`.
 * Drain and call again with the same mode until it returns `GCOMP_OK`.
 * Until then gcomp_encoder_update() returns `GCOMP_ERR_INVALID_ARG` if it is
 * given input, and does nothing if it is not; gcomp_encoder_finish() may be
 * called instead of repeating the flush.
 * Stopping early leaves the peer without data the encoder has already
 * consumed.
 *
 * @code
 * for (;;) {
 *   gcomp_buffer_t out = {buf, sizeof(buf), 0};
 *   gcomp_status_t s = gcomp_encoder_flush(encoder, &out, GCOMP_FLUSH_SYNC);
 *   write_out(buf, out.used);
 *   if (s == GCOMP_OK) break;
 *   if (s != GCOMP_ERR_LIMIT) return s;
 * }
 * @endcode
 *
 * ## Notes
 *
 * - Flushing with nothing buffered writes nothing (beyond any stream header
 *   not yet emitted) and returns `GCOMP_OK`.  It is not an error.
 * - Flushing after @ref gcomp_encoder_finish has completed the stream is an
 *   error: there is nothing left to flush into.
 * - Not every method can flush (the filters, PPMd and shrink among them
 *   cannot).  One that cannot
 *   returns `GCOMP_ERR_UNSUPPORTED`, and would do so before writing anything.
 *
 * @param encoder The encoder
 * @param output Output buffer
 * @param mode @ref GCOMP_FLUSH_SYNC or @ref GCOMP_FLUSH_FULL
 * @return GCOMP_OK when the flush is complete, GCOMP_ERR_LIMIT when more
 *         output space is needed, otherwise an error code
 */
GCOMP_API gcomp_status_t gcomp_encoder_flush(
    gcomp_encoder_t * encoder, gcomp_buffer_t * output, gcomp_flush_t mode);

/**
 * @brief Reset encoder to initial state
 *
 * Resets the encoder to its initial state, allowing it to be reused for a
 * new compression stream without destroying and recreating it. This is more
 * efficient than destroying and recreating the encoder when compressing
 * multiple independent streams with the same options.
 *
 * After reset, the encoder behaves as if it was just created with the same
 * options. Any error state is cleared.
 *
 * @param encoder The encoder to reset
 * @return GCOMP_OK on success, GCOMP_ERR_UNSUPPORTED if the method does not
 *         support reset, or another error code on failure
 */
GCOMP_API gcomp_status_t gcomp_encoder_reset(gcomp_encoder_t * encoder);

/**
 * @brief Update decoder with input data
 *
 * Processes compressed input data and produces decompressed output.
 * This function may be called multiple times with partial input.
 *
 * ## Output buffer too small
 *
 * One call does not necessarily consume all of @p input. Decompression
 * expands, so a small output buffer fills long before the input is used up,
 * and the call returns having consumed only part of it. Keep calling with the
 * same input buffer and a drained output buffer until @p input is used up:
 * `input->used` and `output->used` both say what happened.
 *
 * A call that neither consumes input nor produces output has nothing left to
 * do with what it holds. That is the signal to stop, not `input->used`
 * reaching `input->size`: the decoder can still be holding bits it has read
 * but not yet turned into bytes.
 *
 * @code
 * for (;;) {
 *   gcomp_buffer_t out = {buf, sizeof(buf), 0};
 *   size_t before = in.used;
 *   gcomp_status_t s = gcomp_decoder_update(decoder, &in, &out);
 *   if (s != GCOMP_OK) return s;
 *   write_out(buf, out.used);
 *   if (out.used == 0 && in.used == before) break;
 * }
 * @endcode
 *
 * @param decoder The decoder
 * @param input Input buffer
 * @param output Output buffer
 * @return Status code
 */
GCOMP_API gcomp_status_t gcomp_decoder_update(
    gcomp_decoder_t * decoder, gcomp_buffer_t * input, gcomp_buffer_t * output);

/**
 * @brief Finish decoding
 *
 * Finalizes the decompression stream and validates trailers (if applicable).
 * After calling this, the decoder should not be used for further updates
 * unless reset is called.
 *
 * Idempotent: once finish returns GCOMP_OK (stream complete), subsequent
 * finish calls are safe and return GCOMP_OK without writing output again
 * and without leaking or double-freeing.
 *
 * ## Output buffer too small
 *
 * As with the encoder, `GCOMP_OK` is reserved for a complete stream. If
 * @p output cannot hold what remains, finish writes what fits and returns
 * `GCOMP_ERR_LIMIT`; drain the buffer and call again until it returns
 * `GCOMP_OK`.
 *
 * `GCOMP_ERR_LIMIT` and `GCOMP_ERR_CORRUPT` mean different things here and
 * are worth keeping apart: the first says the decoder has more to give and
 * nowhere to put it, the second says the input ended part way through the
 * stream.
 *
 * @code
 * for (;;) {
 *   gcomp_buffer_t out = {buf, sizeof(buf), 0};
 *   gcomp_status_t s = gcomp_decoder_finish(decoder, &out);
 *   write_out(buf, out.used);
 *   if (s == GCOMP_OK) break;
 *   if (s != GCOMP_ERR_LIMIT) return s;
 * }
 * @endcode
 *
 * @param decoder The decoder
 * @param output Output buffer
 * @return GCOMP_OK when the stream is complete, GCOMP_ERR_LIMIT when more
 *         output space is needed, otherwise an error code
 */
GCOMP_API gcomp_status_t gcomp_decoder_finish(
    gcomp_decoder_t * decoder, gcomp_buffer_t * output);

/**
 * @brief Reset decoder to initial state
 *
 * Resets the decoder to its initial state, allowing it to be reused for a
 * new decompression stream without destroying and recreating it. This is more
 * efficient than destroying and recreating the decoder when decompressing
 * multiple independent streams with the same options.
 *
 * After reset, the decoder behaves as if it was just created with the same
 * options. Any error state is cleared.
 *
 * @param decoder The decoder to reset
 * @return GCOMP_OK on success, GCOMP_ERR_UNSUPPORTED if the method does not
 *         support reset, or another error code on failure
 */
GCOMP_API gcomp_status_t gcomp_decoder_reset(gcomp_decoder_t * decoder);

/**
 * @brief The input a finished decoder read that came after its stream.
 *
 * A container that puts something after a compressed stream - a gzip trailer,
 * a zip data descriptor, the next member - needs to know where the stream
 * ended. ::gcomp_decoder_update() says so through `input->used` for the bytes
 * of the call it is given: at the end of the stream it rewinds `used` to the
 * stream's last byte. But a decoder may have taken bytes in an *earlier* call
 * that turn out to lie past the end, and that call's buffer is gone. deflate
 * is the case: its bit buffer holds up to eight bytes ahead, and when the
 * end-of-block symbol is in them they are kept here rather than lost. bzip2,
 * with `bzip2.concat` false, keeps up to eight the same way.
 *
 * So the bytes that follow the stream are these, then the input from the last
 * call's `input->used` onwards. They are reported once the stream has ended -
 * after ::gcomp_decoder_finish() returns ::GCOMP_OK - and the pointer is valid
 * until the decoder is next updated, reset or destroyed. A method that hands
 * every such byte back through `input->used` reports none.
 *
 * @param decoder The decoder.
 * @param out_bytes Receives the bytes, or NULL when there are none.
 * @param out_length Receives how many.
 * @return GCOMP_OK, or GCOMP_ERR_INVALID_ARG for a NULL argument.
 */
GCOMP_API gcomp_status_t gcomp_decoder_unconsumed(
    const gcomp_decoder_t * decoder, const uint8_t ** out_bytes,
    size_t * out_length);

/**
 * @brief Get the last error status from an encoder
 *
 * @param encoder The encoder
 * @return The last error status, or GCOMP_OK if no error has occurred
 */
GCOMP_API gcomp_status_t gcomp_encoder_get_error(
    const gcomp_encoder_t * encoder);

/**
 * @brief Get the error detail string from an encoder
 *
 * Returns a human-readable string describing the last error. The returned
 * pointer is valid until the encoder is destroyed or another operation is
 * performed on it.
 *
 * @param encoder The encoder
 * @return Error detail string, or empty string if no error has occurred
 */
GCOMP_API const char * gcomp_encoder_get_error_detail(
    const gcomp_encoder_t * encoder);

/**
 * @brief Get the last error status from a decoder
 *
 * @param decoder The decoder
 * @return The last error status, or GCOMP_OK if no error has occurred
 */
GCOMP_API gcomp_status_t gcomp_decoder_get_error(
    const gcomp_decoder_t * decoder);

/**
 * @brief Get the error detail string from a decoder
 *
 * Returns a human-readable string describing the last error. The returned
 * pointer is valid until the decoder is destroyed or another operation is
 * performed on it.
 *
 * @param decoder The decoder
 * @return Error detail string, or empty string if no error has occurred
 */
GCOMP_API const char * gcomp_decoder_get_error_detail(
    const gcomp_decoder_t * decoder);

/**
 * @brief Destroy an encoder
 *
 * @param encoder The encoder to destroy
 */
GCOMP_API void gcomp_encoder_destroy(gcomp_encoder_t * encoder);

/**
 * @brief Destroy a decoder
 *
 * @param decoder The decoder to destroy
 */
GCOMP_API void gcomp_decoder_destroy(gcomp_decoder_t * decoder);

/*
 * Stream callback API — buffer size guidance
 *
 * gcomp_encode_stream_cb and gcomp_decode_stream_cb use an internal buffer of
 * 64 KiB by design, balancing memory use and I/O efficiency. Callers may use
 * 64 KiB or a multiple (e.g. 128 KiB) for their read_cb/write_cb buffers for
 * good throughput. The internal buffer size is not configurable in the current
 * API; any future configurability (e.g. via options) will be documented.
 */

/**
 * @brief Encode data using callback-based streaming
 *
 * Convenience function that encodes input data using read/write callbacks.
 * This function handles encoder creation, multiple update calls, and finish
 * internally. The read callback is called to obtain input data, and the
 * write callback is called to write compressed output data.
 *
 * @param registry The registry to use (can be NULL to use default registry)
 * @param method_name The name of the compression method (e.g., "deflate")
 * @param options Configuration options (can be NULL for defaults)
 * @param read_cb Read callback function (must not be NULL)
 * @param read_ctx Context pointer for read callback
 * @param write_cb Write callback function (must not be NULL)
 * @param write_ctx Context pointer for write callback
 * @return Status code. Returns GCOMP_ERR_IO if a callback returns an I/O error.
 */
GCOMP_API gcomp_status_t gcomp_encode_stream_cb(gcomp_registry_t * registry,
    const char * method_name, gcomp_options_t * options, gcomp_read_cb read_cb,
    void * read_ctx, gcomp_write_cb write_cb, void * write_ctx);

/**
 * @brief Decode data using callback-based streaming
 *
 * Convenience function that decodes compressed data using read/write callbacks.
 * This function handles decoder creation, multiple update calls, and finish
 * internally. The read callback is called to obtain compressed input data, and
 * the write callback is called to write decompressed output data.
 *
 * @param registry The registry to use (can be NULL to use default registry)
 * @param method_name The name of the compression method (e.g., "deflate")
 * @param options Configuration options (can be NULL for defaults)
 * @param read_cb Read callback function (must not be NULL)
 * @param read_ctx Context pointer for read callback
 * @param write_cb Write callback function (must not be NULL)
 * @param write_ctx Context pointer for write callback
 * @return Status code. Returns GCOMP_ERR_IO if a callback returns an I/O error.
 */
GCOMP_API gcomp_status_t gcomp_decode_stream_cb(gcomp_registry_t * registry,
    const char * method_name, gcomp_options_t * options, gcomp_read_cb read_cb,
    void * read_ctx, gcomp_write_cb write_cb, void * write_ctx);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCOMP_STREAM_H
