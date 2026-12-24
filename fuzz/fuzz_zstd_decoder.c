/**
 * @file fuzz_zstd_decoder.c
 *
 * AFL++ fuzz harness for the Zstd decoder.
 *
 * This harness reads arbitrary bytes from stdin and attempts to decode them
 * as a Zstd frame stream. The goal is to find inputs that cause crashes,
 * hangs, or undefined behavior in the decoder.
 *
 * Key areas being tested:
 * - Frame header parsing (magic, descriptor, window, dict_id, content_size)
 * - Block parsing (block header, raw/RLE/compressed blocks)
 * - Entropy decoding (FSE tables, Huffman tables)
 * - Literals section decoding (raw, RLE, compressed, treeless)
 * - Sequences section decoding (FSE state machines, repeat offsets)
 * - Match copy operations (window buffer, boundary handling)
 * - Content checksum validation
 * - Concatenated frame handling
 * - Limit enforcement (expansion ratio, output size, window size)
 *
 * Build with AFL++:
 *   afl-gcc -O2 -o fuzz_zstd_decoder fuzz/fuzz_zstd_decoder.c \
 *       -I include/ -L build/linux/release/apps -lghoti.io-compress-dev
 *
 * Run:
 *   afl-fuzz -i fuzz/corpus/zstd_decoder -o fuzz/findings/zstd_decoder \
 *       -- ./fuzz_zstd_decoder
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ghoti.io/compress/compress.h"
#include "ghoti.io/compress/macros.h"
#include "ghoti.io/compress/options.h"
#include "ghoti.io/compress/registry.h"
#include "ghoti.io/compress/stream.h"
#include "ghoti.io/compress/zstd.h"

#include "fuzz_check.h"

// Maximum input size to prevent excessive memory usage
#define MAX_INPUT_SIZE (1024 * 1024) // 1 MB

// Output buffer size - large enough for most decompressed outputs
#define OUTPUT_BUFFER_SIZE (4 * 1024 * 1024) // 4 MB

/**
 * @brief Read all data from stdin into a buffer
 *
 * @param size_out Output parameter for the number of bytes read
 * @return Pointer to allocated buffer (caller must free), or NULL on error
 */
static uint8_t * read_stdin(size_t * size_out) {
  size_t capacity = 4096;
  size_t size = 0;
  uint8_t * buffer = malloc(capacity);
  if (!buffer) {
    return NULL;
  }

  int c;
  while ((c = getchar()) != EOF) {
    if (size >= MAX_INPUT_SIZE) {
      // Limit input size to prevent excessive memory/time usage
      break;
    }
    if (size >= capacity) {
      capacity *= 2;
      if (capacity > MAX_INPUT_SIZE) {
        capacity = MAX_INPUT_SIZE;
      }
      uint8_t * new_buffer = realloc(buffer, capacity);
      if (!new_buffer) {
        free(buffer);
        return NULL;
      }
      buffer = new_buffer;
    }
    buffer[size++] = (uint8_t)c;
  }

  *size_out = size;
  return buffer;
}

/**
 * @brief Fuzz the Zstd decoder using the streaming API
 *
 * This exercises more code paths than the buffer API by processing
 * input in chunks, testing streaming header/body/trailer parsing.
 */
static void fuzz_decoder_streaming(
    const uint8_t * input, size_t input_size, uint8_t * output) {
  gcomp_decoder_t * decoder = NULL;
  gcomp_status_t status;

  // Create decoder with concat enabled to test multi-frame handling
  gcomp_options_t * opts = NULL;
  gcomp_options_create(&opts);
  if (opts) {
    gcomp_options_set_bool(opts, "zstd.concat", 1);
    // Set reasonable limits to prevent fuzzer from timing out on bombs
    gcomp_options_set_uint64(
        opts, "limits.max_output_bytes", OUTPUT_BUFFER_SIZE);
    gcomp_options_set_uint64(opts, "limits.max_expansion_ratio", 100);
    gcomp_options_set_uint64(
        opts, "limits.max_window_bytes", 4 * 1024 * 1024); // 4 MB max window
    gcomp_options_set_uint64(
        opts, "limits.max_memory_bytes", 16 * 1024 * 1024); // 16 MB max memory
  }

  status =
      gcomp_decoder_create(gcomp_registry_default(), "zstd", opts, &decoder);
  fuzz_check_created(status);
  if (opts) {
    gcomp_options_destroy(opts);
  }
  if (status != GCOMP_OK) {
    return;
  }

  // Process input in variable-sized chunks to stress test the streaming
  size_t input_offset = 0;
  size_t output_offset = 0;
  size_t chunk_size = 1; // Start with 1-byte chunks, vary later

  int failed = 0;
  while (input_offset < input_size) {
    // Vary chunk size to test different streaming patterns
    // This catches bugs where header fields cross chunk boundaries
    chunk_size = (chunk_size * 7 + 13) % 1024 + 1;
    size_t remaining = input_size - input_offset;
    if (chunk_size > remaining) {
      chunk_size = remaining;
    }

    gcomp_buffer_t in_buf = {
        .data = (void *)(input + input_offset), .size = chunk_size, .used = 0};

    size_t out_remaining = OUTPUT_BUFFER_SIZE - output_offset;
    if (out_remaining == 0) {
      // Output buffer full, stop
      break;
    }

    gcomp_buffer_t out_buf = {
        .data = output + output_offset, .size = out_remaining, .used = 0};

    status = gcomp_decoder_update(decoder, &in_buf, &out_buf);
    fuzz_check_data_status(status, &failed);

    input_offset += in_buf.used;
    output_offset += out_buf.used;

    // Stop on error (but don't crash - errors are expected for fuzz input)
    if (status != GCOMP_OK && status != GCOMP_ERR_LIMIT) {
      break;
    }
    // No progress: the stream has ended and left input over, or the output is
    // full.
    if (in_buf.used == 0 && out_buf.used == 0) {
      break;
    }
  }

  // Try to finish (may fail for incomplete/corrupt streams - that's fine)
  gcomp_buffer_t out_buf = {.data = output + output_offset,
      .size = OUTPUT_BUFFER_SIZE - output_offset,
      .used = 0};
  fuzz_check_data_status(gcomp_decoder_finish(decoder, &out_buf), &failed);

  gcomp_decoder_destroy(decoder);
}

/**
 * @brief Fuzz the Zstd decoder using the simple buffer API
 */
static void fuzz_decoder_buffer(
    const uint8_t * input, size_t input_size, uint8_t * output) {
  size_t output_size = OUTPUT_BUFFER_SIZE;

  // Set reasonable limits
  gcomp_options_t * opts = NULL;
  gcomp_options_create(&opts);
  if (opts) {
    gcomp_options_set_uint64(
        opts, "limits.max_output_bytes", OUTPUT_BUFFER_SIZE);
    gcomp_options_set_uint64(opts, "limits.max_expansion_ratio", 100);
    gcomp_options_set_uint64(opts, "limits.max_window_bytes", 4 * 1024 * 1024);
  }

  // This may fail for invalid input - that's expected and fine
  fuzz_check_buffer_status(gcomp_decode_buffer(NULL, "zstd", opts, input,
      input_size, output, output_size, &output_size));

  if (opts) {
    gcomp_options_destroy(opts);
  }
}

int main(GCOMP_MAYBE_UNUSED(int argc), GCOMP_MAYBE_UNUSED(char ** argv)) {

  // Read input from stdin
  size_t input_size = 0;
  uint8_t * input = read_stdin(&input_size);
  if (!input) {
    return 0; // Memory allocation failure - not a bug in the library
  }

  // Allocate output buffer
  uint8_t * output = malloc(OUTPUT_BUFFER_SIZE);
  if (!output) {
    free(input);
    return 0;
  }

  // Test both APIs to maximize coverage
  fuzz_decoder_streaming(input, input_size, output);
  fuzz_decoder_buffer(input, input_size, output);

  free(output);
  free(input);

  return 0;
}
