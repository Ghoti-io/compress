/**
 * @file fuzz_ppmd_encoder.c
 *
 * AFL++ fuzz harness for the ppmd encoder.
 *
 * Reads arbitrary plaintext from stdin and encodes it, streaming and in one
 * shot, at a window size taken from the input. An error from the encoder is
 * not a finding. A crash is.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ghoti.io/compress/ppmd.h"
#include "ghoti.io/compress/compress.h"
#include "ghoti.io/compress/macros.h"
#include "ghoti.io/compress/options.h"
#include "ghoti.io/compress/registry.h"
#include "ghoti.io/compress/stream.h"

#include "fuzz_check.h"

static gcomp_registry_t * registry;

#define MAX_INPUT_SIZE (256 * 1024)
#define OUTPUT_BUFFER_SIZE (2 * MAX_INPUT_SIZE + 64 * 1024)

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

static int64_t window_from(const uint8_t * input, size_t input_size) {
  /* One number from the first two bytes that picks the settings. */
  unsigned lo = input_size > 0 ? input[0] : 0;
  unsigned hi = input_size > 1 ? input[1] : 0;
  return (int64_t)(lo | hi << 8);
}

static int64_t level_from(const uint8_t * input, size_t input_size) {
  (void)input;
  (void)input_size;
  return 0;
}

/* Which variant, and small settings, so that a short input fills the memory
 * and reaches the restarts, the joining of free blocks and the cut-back. */
static const char * method_of(int64_t cfg) {
  return (cfg & 1) ? "ppmd8" : "ppmd7";
}

static void set_model(gcomp_options_t * opts, int64_t cfg) {
  static const uint32_t memory[8] = {
      2048, 2051, 3000, 4096, 8192, 20001, 65536, 1u << 20};
  const uint32_t order = 2u + (uint32_t)((cfg >> 8) & 63);
  if (cfg & 1) {
    gcomp_options_set_uint64(opts, "ppmd8.order", order > 16u ? order % 15u + 2u : order);
    gcomp_options_set_uint64(opts, "ppmd8.memory_size", memory[(cfg >> 2) & 7]);
    gcomp_options_set_bool(opts, "ppmd8.cut_off", (cfg >> 1) & 1);
  }
  else {
    gcomp_options_set_uint64(opts, "ppmd7.order", order > 64u ? 64u : order);
    gcomp_options_set_uint64(opts, "ppmd7.memory_size", memory[(cfg >> 2) & 7]);
  }
}

static gcomp_options_t * encoder_options(int64_t cfg, int64_t level) {
  gcomp_options_t * opts = NULL;
  (void)level;
  gcomp_options_create(&opts);
  if (opts) {
    set_model(opts, cfg);
  }
  return opts;
}

static void fuzz_encoder_buffer(const uint8_t * input, size_t input_size,
    uint8_t * output, int64_t lgwin, int64_t level) {
  size_t output_size = OUTPUT_BUFFER_SIZE;
  gcomp_options_t * opts = encoder_options(lgwin, level);
  gcomp_encode_buffer(registry, method_of(lgwin), opts, input, input_size, output,
      output_size, &output_size);
  if (opts) {
    gcomp_options_destroy(opts);
  }
}

static void fuzz_encoder_streaming(const uint8_t * input, size_t input_size,
    uint8_t * output, int64_t lgwin, int64_t level) {
  gcomp_encoder_t * encoder = NULL;
  gcomp_options_t * opts = encoder_options(lgwin, level);
  gcomp_status_t status =
      gcomp_encoder_create(registry, method_of(lgwin), opts, &encoder);
  fuzz_check_created(status);
  if (opts) {
    gcomp_options_destroy(opts);
  }
  if (status != GCOMP_OK) {
    return;
  }

  size_t in_offset = 0;
  size_t out_offset = 0;
  size_t chunk_size = 1;
  int flushed = 0;

  while (in_offset < input_size && out_offset < OUTPUT_BUFFER_SIZE) {
    chunk_size = (chunk_size * 7 + 13) % 1024 + 1;
    size_t remaining = input_size - in_offset;
    if (chunk_size > remaining) {
      chunk_size = remaining;
    }

    gcomp_buffer_t in_buf = {
        .data = (void *)(input + in_offset), .size = chunk_size, .used = 0};
    gcomp_buffer_t out_buf = {.data = output + out_offset,
        .size = OUTPUT_BUFFER_SIZE - out_offset,
        .used = 0};

    status = gcomp_encoder_update(encoder, &in_buf, &out_buf);
    in_offset += in_buf.used;
    out_offset += out_buf.used;
    if (status != GCOMP_OK || (in_buf.used == 0 && out_buf.used == 0)) {
      gcomp_encoder_destroy(encoder);
      return;
    }

    if (!flushed && in_offset * 2 >= input_size &&
        out_offset < OUTPUT_BUFFER_SIZE) {
      gcomp_buffer_t flush_buf = {.data = output + out_offset,
          .size = OUTPUT_BUFFER_SIZE - out_offset,
          .used = 0};
      status = gcomp_encoder_flush(encoder, &flush_buf, GCOMP_FLUSH_SYNC);
      out_offset += flush_buf.used;
      flushed = 1;
      if (status != GCOMP_OK && status != GCOMP_ERR_LIMIT) {
        gcomp_encoder_destroy(encoder);
        return;
      }
    }
  }

  if (out_offset < OUTPUT_BUFFER_SIZE) {
    gcomp_buffer_t finish_buf = {.data = output + out_offset,
        .size = OUTPUT_BUFFER_SIZE - out_offset,
        .used = 0};
    gcomp_encoder_finish(encoder, &finish_buf);
  }
  gcomp_encoder_destroy(encoder);
}

int main(GCOMP_MAYBE_UNUSED(int argc), GCOMP_MAYBE_UNUSED(char ** argv)) {
  registry = gcomp_registry_default();
  if (!registry) {
    return 0;
  }

  size_t input_size = 0;
  uint8_t * input = read_stdin(&input_size);
  if (!input) {
    return 0;
  }

  uint8_t * output = malloc(OUTPUT_BUFFER_SIZE);
  if (!output) {
    free(input);
    return 0;
  }

  int64_t lgwin = window_from(input, input_size);
  int64_t level = level_from(input, input_size);
  fuzz_encoder_streaming(input, input_size, output, lgwin, level);
  fuzz_encoder_buffer(input, input_size, output, lgwin, level);

  free(output);
  free(input);
  return 0;
}
