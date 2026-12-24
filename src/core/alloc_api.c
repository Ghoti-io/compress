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
 * @file alloc_api.c
 *
 * gcomp_encode_alloc() and gcomp_decode_alloc(): the buffer API without
 * having to know the size first.
 *
 * ## Why decoding needs this and encoding does not, quite
 *
 * gcomp_encode_bound() answers the encoder's question outright, so
 * gcomp_encode_alloc() is a short function: take the bound, allocate it,
 * encode, hand back a buffer trimmed to what was written.
 *
 * Decoding has no such answer.  Some formats state the decompressed size in
 * their header and some do not, and none of them can be trusted about it
 * without limits: the number comes from the stream.  So this takes the size
 * where it is offered, treats it as a hint rather than a promise, and
 * otherwise grows a buffer as the decoder fills it.
 *
 * ## Growth, and why it stays inside the limits
 *
 * Every enlargement is checked against `limits.max_output_bytes` before it is
 * made, so a decompression bomb is refused by the same ceiling that bounds the
 * decoders themselves rather than by running the machine out of memory first.
 * A caller who wants a different ceiling sets that option; a caller who sets it
 * to zero has asked for no ceiling and gets none.
 *
 * Doubling, starting from whichever is larger of 64 KB and four times the
 * input.  Four is a poor guess at a compression ratio and is meant to be: it
 * only decides how many reallocations a stream that beats it will cost.
 */

#include <ghoti.io/compress/macros.h>

#include "alloc_internal.h"
#include "registry_internal.h"
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
#include <ghoti.io/cutil/safemath.h>
#include <stddef.h>
#include <stdint.h>

/// Smallest buffer worth starting a decode with.
#define GCOMP_ALLOC_MIN_CAPACITY (64u * 1024u)

void gcomp_buffer_free(gcomp_registry_t * registry, void * data) {
  if (!data) {
    return;
  }
  if (!registry) {
    registry = gcomp_registry_default();
  }
  const gcomp_allocator_t * alloc =
      registry ? gcomp_registry_get_allocator(registry) : NULL;
  gcomp_free(alloc, data);
}

/**
 * @brief Encode into a buffer that grows, for a method that gives no bound.
 *
 * lzma and the PPMd methods have none: their worst cases are many times the
 * input and no input gets near them.
 */
static gcomp_status_t encode_growing(gcomp_registry_t * registry,
    const gcomp_allocator_t * alloc, const char * method_name,
    gcomp_options_t * options, const void * input_data, size_t input_size,
    uint8_t ** buf_out, size_t * capacity_out, size_t * written_out) {
  gcomp_encoder_t * encoder = NULL;
  gcomp_status_t s =
      gcomp_encoder_create(registry, method_name, options, &encoder);
  if (s != GCOMP_OK) {
    return s;
  }
  // Most input shrinks; an eighth over it covers most of what does not.
  size_t capacity = GCOMP_ALLOC_MIN_CAPACITY;
  if (input_size > capacity) {
    capacity = input_size;
  }
  if (capacity <= SIZE_MAX - capacity / 8u) {
    capacity += capacity / 8u;
  }
  uint8_t * buf = gcomp_malloc(alloc, capacity);
  if (!buf) {
    gcomp_encoder_destroy(encoder);
    return GCOMP_ERR_MEMORY;
  }
  gcomp_buffer_t in = {(void *)(uintptr_t)input_data, input_size, 0};
  gcomp_buffer_t out = {buf, capacity, 0};
  for (;;) {
    const size_t in_before = in.used;
    const size_t out_before = out.used;
    if (in.used < in.size) {
      s = gcomp_encoder_update(encoder, &in, &out);
      if (s != GCOMP_OK) {
        break;
      }
      if (out.used < out.size) {
        if (in.used == in_before && out.used == out_before) {
          s = GCOMP_ERR_INTERNAL;
          break;
        }
        continue;
      }
    }
    else {
      s = gcomp_encoder_finish(encoder, &out);
      if (s != GCOMP_ERR_LIMIT) {
        break;
      }
    }
    if (out.size > SIZE_MAX / 2u) {
      s = GCOMP_ERR_LIMIT;
      break;
    }
    uint8_t * grown = gcomp_realloc(alloc, buf, out.size * 2u);
    if (!grown) {
      s = GCOMP_ERR_MEMORY;
      break;
    }
    buf = grown;
    out.data = grown;
    out.size *= 2u;
  }
  gcomp_encoder_destroy(encoder);
  if (s != GCOMP_OK) {
    gcomp_free(alloc, buf);
    return s;
  }
  *buf_out = buf;
  *capacity_out = out.size;
  *written_out = out.used;
  return GCOMP_OK;
}

gcomp_status_t gcomp_encode_alloc(gcomp_registry_t * registry,
    const char * method_name, gcomp_options_t * options,
    const void * input_data, size_t input_size, void ** data_out,
    size_t * size_out) {
  if (!method_name || !data_out || !size_out) {
    return GCOMP_ERR_INVALID_ARG;
  }
  *data_out = NULL;
  *size_out = 0;
  if (!input_data && input_size > 0) {
    return GCOMP_ERR_INVALID_ARG;
  }

  if (!registry) {
    registry = gcomp_registry_default();
    if (!registry) {
      return GCOMP_ERR_INTERNAL;
    }
  }
  const gcomp_allocator_t * alloc = gcomp_registry_get_allocator(registry);

  size_t bound = 0;
  gcomp_status_t s =
      gcomp_encode_bound(registry, method_name, options, input_size, &bound);
  uint8_t * buf = NULL;
  size_t capacity = 0;
  size_t written = 0;
  if (s == GCOMP_ERR_UNSUPPORTED) {
    // No such method, or one without a bound: creating the encoder tells.
    s = encode_growing(registry, alloc, method_name, options, input_data,
        input_size, &buf, &capacity, &written);
    if (s != GCOMP_OK) {
      return s;
    }
  }
  else if (s != GCOMP_OK) {
    return s;
  }
  else {
    // gcomp_encode_buffer() refuses a zero capacity, and a format that writes
    // nothing for an empty input would otherwise land there.
    capacity = bound ? bound : 1u;
    buf = gcomp_malloc(alloc, capacity);
    if (!buf) {
      return GCOMP_ERR_MEMORY;
    }
    s = gcomp_encode_buffer(registry, method_name, options, input_data,
        input_size, buf, capacity, &written);
    if (s != GCOMP_OK) {
      gcomp_free(alloc, buf);
      return s;
    }
  }

  // Give back the slack.  A bound is a worst case, and on data that compresses
  // it is most of the allocation.  A realloc that declines to shrink is not a
  // failure - the buffer is still correct - so its answer is only taken when
  // it gives one.
  if (written < capacity) {
    uint8_t * shrunk = gcomp_realloc(alloc, buf, written ? written : 1u);
    if (shrunk) {
      buf = shrunk;
    }
  }

  *data_out = buf;
  *size_out = written;
  return GCOMP_OK;
}

gcomp_status_t gcomp_decode_alloc(gcomp_registry_t * registry,
    const char * method_name, gcomp_options_t * options,
    const void * input_data, size_t input_size, void ** data_out,
    size_t * size_out) {
  if (!method_name || !data_out || !size_out) {
    return GCOMP_ERR_INVALID_ARG;
  }
  *data_out = NULL;
  *size_out = 0;
  if (!input_data && input_size > 0) {
    return GCOMP_ERR_INVALID_ARG;
  }

  if (!registry) {
    registry = gcomp_registry_default();
    if (!registry) {
      return GCOMP_ERR_INTERNAL;
    }
  }
  const gcomp_allocator_t * alloc = gcomp_registry_get_allocator(registry);

  const uint64_t max_output =
      gcomp_limits_read_output_max(options, GCOMP_DEFAULT_MAX_OUTPUT_BYTES);

  // A starting size.  If the header states a content size, use it: it is the
  // right answer when it is honest, and when it is not, the growth loop and
  // the output limit below both still apply, so believing it costs nothing
  // more than one wrong allocation.
  size_t capacity = GCOMP_ALLOC_MIN_CAPACITY;
  int have_exact_size = 0;
  uint64_t exact_size = 0;
  {
    size_t four_x = 0;
    if (gcu_safe_mul_size(input_size, 4u, &four_x) && four_x > capacity) {
      capacity = four_x;
    }
    gcomp_stream_info_t info;
    if (gcomp_peek(registry, method_name, options, input_data, input_size,
            &info, NULL) == GCOMP_OK &&
        info.has_content_size &&
        (max_output == 0 || info.content_size <= max_output) &&
        info.content_size <= (uint64_t)(size_t)-1) {
      have_exact_size = 1;
      exact_size = info.content_size;
      if (info.content_size > 0) {
        capacity = (size_t)info.content_size;
      }
    }
  }
  if (max_output != 0 && (uint64_t)capacity > max_output) {
    capacity = (size_t)max_output;
  }
  if (capacity == 0) {
    capacity = 1u;
  }

  // When the frame states its size, decode against that size rather than
  // against the expansion ratio.
  //
  // The ratio exists to bound output for a stream that does not say how large
  // it is, and it does that by guessing.  Its default is the most the format
  // can encode, and refuses nothing legitimate; a caller's smaller one refuses
  // any stream that compresses harder than that, which ordinary data does.  A
  // 200 KB run of structured text goes to 89 bytes here, 2247:1.
  //
  // An exact ceiling is strictly the safer of the two, not a relaxation: the
  // output cannot exceed the declared size, the declared size has already been
  // checked against the caller's own max_output_bytes above, and a frame that
  // lies low is caught when the decoder overruns it.  What is given up is the
  // ratio's guess, which had nothing to add once the real number is known.
  //
  // The caller's options are not modified; a copy carries the change.
  // A declared size of 0 says nothing about what may follow. And the size is
  // one frame's: a stream of several holds more, so a LIMIT under it is tried
  // again under the caller's own limits.
  const size_t first_capacity = capacity;
  gcomp_options_t * decode_opts = NULL;
attempt:
  decode_opts = NULL;
  capacity = first_capacity;
  if (have_exact_size && exact_size > 0) {
    gcomp_status_t co = options
        ? gcomp_options_clone(options, &decode_opts)
        : gcomp_options_create(&decode_opts);
    if (co != GCOMP_OK) {
      return co;
    }
    if (gcomp_options_set_uint64(
            decode_opts, "limits.max_output_bytes", exact_size) != GCOMP_OK ||
        gcomp_options_set_uint64(
            decode_opts, "limits.max_expansion_ratio", 0) != GCOMP_OK) {
      // Frozen options, or an allocation failure.  Fall back to the caller's
      // own, which is correct if less forgiving.
      gcomp_options_destroy(decode_opts);
      decode_opts = NULL;
    }
  }

  gcomp_decoder_t * dec = NULL;
  gcomp_status_t s = gcomp_decoder_create(
      registry, method_name, decode_opts ? decode_opts : options, &dec);
  if (s != GCOMP_OK) {
    gcomp_options_destroy(decode_opts);
    return s;
  }

  uint8_t * buf = gcomp_malloc(alloc, capacity);
  if (!buf) {
    gcomp_decoder_destroy(dec);
    gcomp_options_destroy(decode_opts);
    return GCOMP_ERR_MEMORY;
  }

  gcomp_buffer_t in = {input_data, input_size, 0};
  size_t produced = 0;
  int finishing = 0;

  for (;;) {
    int at_ceiling = 0;
    if (produced == capacity) {
      // Full.  Grow if there is room to grow into, so that the next call is
      // not made with nowhere to put its answer.
      size_t next = 0;
      if ((max_output != 0 && (uint64_t)capacity >= max_output) ||
          !gcu_safe_mul_size(capacity, 2u, &next)) {
        at_ceiling = 1;
      }
      else {
        if (max_output != 0 && (uint64_t)next > max_output) {
          next = (size_t)max_output;
        }
        uint8_t * grown = gcomp_realloc(alloc, buf, next);
        if (!grown) {
          s = GCOMP_ERR_MEMORY;
          break;
        }
        buf = grown;
        capacity = next;
      }
      // Being at the ceiling with a full buffer is not itself a failure: a
      // stream whose output is exactly the ceiling decodes correctly and ends
      // there.  Deciding otherwise here would refuse it - which it did, and
      // which examples/detect_and_decode.c ran into on the first file it was
      // pointed at, because a caller that knows the content size sets the
      // ceiling to exactly that.  So carry on and let the decoder say: with no
      // room, update() makes no progress, which is the documented signal to
      // finish, and finish() answers GCOMP_OK for a complete stream or
      // GCOMP_ERR_LIMIT when it really does have more to give.
    }

    gcomp_buffer_t out = {buf, capacity, produced};
    size_t before_in = in.used;
    size_t before_out = produced;

    if (!finishing) {
      s = gcomp_decoder_update(dec, &in, &out);
      if (s != GCOMP_OK) {
        break;
      }
      produced = out.used;
      // The documented stop condition (stream.h): a call that neither consumes
      // input nor produces output has nothing left to do with what it holds.
      // Not `in.used == in.size`, because the decoder can still be holding
      // bits it has read and not yet turned into bytes.
      if (in.used == before_in && produced == before_out) {
        finishing = 1;
      }
      continue;
    }

    s = gcomp_decoder_finish(dec, &out);
    produced = out.used;
    if (s == GCOMP_OK) {
      break;
    }
    if (s != GCOMP_ERR_LIMIT) {
      break;
    }
    // GCOMP_ERR_LIMIT from finish means more output is staged than fits.  If
    // the buffer did not fill, the limit came from somewhere else - an output
    // ceiling inside the decoder - and growing would not help.
    if (produced < capacity) {
      break;
    }
    if (at_ceiling) {
      break; // Genuinely more output than the caller allowed.
    }
    s = GCOMP_OK; // Grow on the next turn of the loop and ask again.
  }

  if (s != GCOMP_OK) {
    gcomp_free(alloc, buf);
    gcomp_decoder_destroy(dec);
    const int retry = s == GCOMP_ERR_LIMIT && decode_opts != NULL;
    gcomp_options_destroy(decode_opts);
    if (retry) {
      have_exact_size = 0;
      goto attempt;
    }
    return s;
  }
  gcomp_decoder_destroy(dec);
  gcomp_options_destroy(decode_opts);

  if (produced < capacity) {
    uint8_t * shrunk = gcomp_realloc(alloc, buf, produced ? produced : 1u);
    if (shrunk) {
      buf = shrunk;
    }
  }

  *data_out = buf;
  *size_out = produced;
  return GCOMP_OK;
}
