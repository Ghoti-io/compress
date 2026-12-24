/**
 * @file fuzz_ppmd_decoder.c
 *
 * AFL++ fuzz harness for the ppmd decoder.
 *
 * Reads arbitrary bytes from stdin and feeds them to the streaming and
 * one-shot decoders. A crash, an ASan report, or a hang is a finding. A
 * corrupt stream that returns an error is not.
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
#define OUTPUT_BUFFER_SIZE (4 * 1024 * 1024)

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

static gcomp_options_t * decoder_options(int64_t cfg, size_t size) {
  gcomp_options_t * opts = NULL;
  gcomp_options_create(&opts);
  if (!opts) {
    return NULL;
  }
  set_model(opts, cfg);
  if (!(cfg & 1) && size != 0) {
    gcomp_options_set_uint64(opts, "ppmd7.uncompressed_size", size);
  }
  gcomp_options_set_uint64(opts, "limits.max_output_bytes", OUTPUT_BUFFER_SIZE);
  gcomp_options_set_uint64(opts, "limits.max_memory_bytes", 32u << 20);
  gcomp_options_set_uint64(opts, "limits.max_expansion_ratio", 4096);
  return opts;
}

static void fuzz_decoder_streaming(const uint8_t * input, size_t input_size,
    uint8_t * output, int64_t cfg) {
  gcomp_decoder_t * decoder = NULL;
  gcomp_options_t * opts = decoder_options(cfg, (size_t)(cfg >> 14) * 1000u);
  gcomp_status_t status =
      gcomp_decoder_create(registry, method_of(cfg), opts, &decoder);
  fuzz_check_created(status);
  if (opts) {
    gcomp_options_destroy(opts);
  }
  if (status != GCOMP_OK) {
    return;
  }

  size_t input_offset = 0;
  size_t output_offset = 0;
  size_t chunk_size = 1;

  int failed = 0;
  while (input_offset < input_size && output_offset < OUTPUT_BUFFER_SIZE) {
    chunk_size = (chunk_size * 7 + 13) % 1024 + 1;
    size_t remaining = input_size - input_offset;
    if (chunk_size > remaining) {
      chunk_size = remaining;
    }

    gcomp_buffer_t in_buf = {
        .data = (void *)(input + input_offset), .size = chunk_size, .used = 0};
    gcomp_buffer_t out_buf = {.data = output + output_offset,
        .size = OUTPUT_BUFFER_SIZE - output_offset,
        .used = 0};

    status = gcomp_decoder_update(decoder, &in_buf, &out_buf);
    fuzz_check_data_status(status, &failed);
    input_offset += in_buf.used;
    output_offset += out_buf.used;
    if (status != GCOMP_OK && status != GCOMP_ERR_LIMIT) {
      break;
    }
    if (in_buf.used == 0 && out_buf.used == 0) {
      break;
    }
  }

  if (output_offset < OUTPUT_BUFFER_SIZE) {
    gcomp_buffer_t out_buf = {.data = output + output_offset,
        .size = OUTPUT_BUFFER_SIZE - output_offset,
        .used = 0};
    fuzz_check_data_status(gcomp_decoder_finish(decoder, &out_buf), &failed);
  }
  gcomp_decoder_destroy(decoder);
}

static void fuzz_decoder_buffer(const uint8_t * input, size_t input_size,
    uint8_t * output, int64_t cfg) {
  size_t output_size = OUTPUT_BUFFER_SIZE;
  gcomp_options_t * opts = decoder_options(cfg, (size_t)(cfg >> 14) * 1000u);
  fuzz_check_buffer_status(gcomp_decode_buffer(registry, method_of(cfg), opts,
      input, input_size, output, output_size, &output_size));
  if (opts) {
    gcomp_options_destroy(opts);
  }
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

  /* The first two bytes are settings and the rest is the stream. */
  if (input_size > 2) {
    const int64_t cfg = (int64_t)(input[0] | (unsigned)input[1] << 8);
    fuzz_decoder_streaming(input + 2, input_size - 2, output, cfg);
    fuzz_decoder_buffer(input + 2, input_size - 2, output, cfg);
  }

  free(output);
  free(input);
  return 0;
}
