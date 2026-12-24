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
 * @file ppmd_codec_body.h
 *
 * PPMd's range coders and the streaming encoder and decoder over the model,
 * written once and included for each variant after ppmd_model_body.h. Like that
 * file it defines static functions and has no include guard. The including
 * source gives:
 *
 *   PPMD_I             0 for variant H, 1 for variant I
 *   PPMD_NAME          the method's name
 *   PPMD_ORDER_MAX, PPMD_ORDER_DEFAULT
 *   PPMD_MEMORY_MIN, PPMD_MEMORY_MAX, PPMD_MEMORY_DEFAULT
 *
 * **The two coders.** H's is LZMA's: a carry goes back into bytes already
 * made, a stream starts with a zero byte, and the range is refilled below 2^24.
 * I's has no carry: when the top bytes will not settle the range is cut down to
 * 15 bits instead, which costs a little and means that the coder's `low` has to
 * be followed by the decoder too.
 *
 * **Stopping anywhere.** A symbol is one step for each context it is looked for
 * in, and the coder only wants bytes between the steps. So the decoder's state
 * is which step it is at, and it can run out of input before any byte. It never
 * reads a byte past the end of its stream.
 */

#include <ghoti.io/compress/macros.h>

#include "../../core/registry_internal.h"
#include "../../core/stream_internal.h"
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/method.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>

#define RC_TOP (1u << 24)
#define RC_BOTTOM (1u << 15)
/** Bytes a coder's start takes. */
#define RC_START (PPMD_I ? 4u : 5u)
/** What `uncompressed_size` holds when the size is not known. */
#define PPMD_SIZE_UNKNOWN UINT64_MAX

/** Read the order and the memory size, which both directions take. */
static const char * ppmd_read_options(
    const gcomp_options_t * options, unsigned * order, uint32_t * memory) {
  uint64_t o = PPMD_ORDER_DEFAULT, mem = PPMD_MEMORY_DEFAULT;
  if (options) {
    (void)gcomp_options_get_uint64(options, PPMD_NAME ".order", &o);
    (void)gcomp_options_get_uint64(options, PPMD_NAME ".memory_size", &mem);
  }
  if (o < 2u || o > PPMD_ORDER_MAX) {
    return PPMD_NAME ": the order is out of range";
  }
  if (mem < PPMD_MEMORY_MIN || mem > PPMD_MEMORY_MAX) {
    return PPMD_NAME ": the memory size is out of range";
  }
  *order = (unsigned)o;
  *memory = (uint32_t)mem;
  return NULL;
}

#if PPMD_I
/** Whether running out of memory cuts the model back rather than restarting. */
static unsigned ppmd_read_cut_off(const gcomp_options_t * options) {
  int cut_off = 0;
  if (options) {
    (void)gcomp_options_get_bool(options, PPMD_NAME ".cut_off", &cut_off);
  }
  return cut_off != 0;
}
#endif

/* ---- the decoder ------------------------------------------------------------------- */

typedef enum {
  D_START,   /* reading the coder's first bytes */
  D_SYMBOL,  /* about to look a symbol up in the longest context */
  D_EMIT,    /* found with no escape: hand the byte over */
  D_FOUND,   /* then refill the range, and learn it */
  D_EMIT_ESC,
  D_FOUND_ESC, /* the same after an escape */
  D_ESCAPED, /* not in this context: refill, and try a shorter one */
  D_DONE,
  D_FAILED
} pd_stage_t;

typedef struct {
  gcomp_decoder_t * pub;
  const gcomp_allocator_t * alloc;
  uint64_t max_out, max_ratio;
  uint64_t size; /* where to stop, or PPMD_SIZE_UNKNOWN for at the end mark */
  uint32_t range, code;
#if PPMD_I
  uint32_t low;
#endif
  unsigned started; /* how many of the first bytes have been read */
  pd_stage_t stage;
  gcomp_status_t err;
  uint8_t symbol;
  uint64_t produced, in_total;
  pm_t m;
} pd_t;

typedef struct {
  const uint8_t * in;
  const uint8_t * end;
  gcomp_buffer_t * out;
} pd_io_t;

typedef enum { R_NEED_INPUT, R_NEED_OUTPUT, R_DONE, R_ERROR } pd_run_t;

#define DFAIL(st, status, ...)                                                 \
  ((st)->stage = D_FAILED,                                                     \
      (st)->err = gcomp_decoder_set_error((st)->pub, (status), __VA_ARGS__))

static void pd_restart(pd_t * st) {
  st->range = 0xFFFFFFFFu;
  st->code = 0;
#if PPMD_I
  st->low = 0;
#endif
  st->started = 0;
  st->stage = D_START;
  st->err = GCOMP_OK;
  st->symbol = 0;
  st->produced = st->in_total = 0;
  pm_begin(&st->m);
}

/** Refill the range. 0 when that wants a byte there is none of; calling again
 * goes on from there. */
static inline int pd_normalize(pd_t * st, pd_io_t * io) {
#if PPMD_I
  while ((st->low ^ (st->low + st->range)) < RC_TOP || st->range < RC_BOTTOM) {
    if (io->in == io->end) {
      return 0;
    }
    if ((st->low ^ (st->low + st->range)) >= RC_TOP) {
      st->range = (0u - st->low) & (RC_BOTTOM - 1u);
    }
    st->code = (st->code << 8) | *io->in++;
    st->range <<= 8;
    st->low <<= 8;
    st->in_total++;
  }
#else
  while (st->range < RC_TOP) {
    if (io->in == io->end) {
      return 0;
    }
    st->code = (st->code << 8) | *io->in++;
    st->range <<= 8;
    st->in_total++;
  }
#endif
  return 1;
}

/** Divide the range by a total, and say where in the total the code is. */
static inline uint32_t pd_threshold(pd_t * st, uint32_t total) {
  st->range /= total;
  return st->code / st->range;
}

static inline void pd_take(pd_t * st, uint32_t start, uint32_t width) {
  start *= st->range;
  st->code -= start;
#if PPMD_I
  st->low += start;
#endif
  st->range *= width;
}

/** Look the symbol up in the longest context. */
static inline void pd_first(pd_t * st) {
  pm_t * m = &st->m;
  const uint32_t c = m->cur;
  const unsigned n = ctx_count(m, c);
  if (n == 1u) {
    uint16_t * p = pm_bin(m, c);
    const uint32_t bound = (st->range >> PM_BIN_BITS) * *p;
    if (st->code < bound) {
      st->range = bound;
      st->symbol = m->a[ctx_single(c)];
      pm_bin_hit(m, c, p);
      st->stage = D_EMIT;
      return;
    }
    st->code -= bound;
#if PPMD_I
    st->low += bound;
    st->range &= ~((1u << PM_BIN_BITS) - 1u);
#endif
    st->range -= bound;
    pm_bin_miss(m, c, p);
    st->stage = D_ESCAPED;
    return;
  }
  {
    const uint32_t list = ctx_list(m, c);
    uint32_t total = ctx_total(m, c), at, sum = 0, e = list;
    unsigned i;
#if PPMD_I
    if (total > st->range) {
      total = st->range;
    }
#endif
    at = pd_threshold(st, total);
    if (at >= total) {
      DFAIL(st, GCOMP_ERR_CORRUPT, PPMD_NAME ": a code outside its range");
      return;
    }
    for (i = 0; i < n; i++, e += PM_ENTRY) {
      const uint32_t f = m->a[e + 1u];
      if (at < sum + f) {
        pd_take(st, sum, f);
        st->symbol = m->a[e];
        pm_hit(m, c, list, e);
        st->stage = D_EMIT;
        return;
      }
      sum += f;
    }
    pd_take(st, sum, total - sum);
    pm_miss(m, list, n);
    st->stage = D_ESCAPED;
  }
}

/** Look it up in a shorter one, the symbols of the longer ones being masked. */
static inline void pd_masked(pd_t * st, unsigned n0) {
  pm_t * m = &st->m;
  const uint32_t c = m->cur, list = ctx_list(m, c);
  const unsigned n = ctx_count(m, c);
  uint32_t esc, sum = 0, total, limit, at, e = list;
  pm_see_t * s = pm_see(m, n0, &esc);
  unsigned i;
  for (i = 0; i < n; i++, e += PM_ENTRY) {
    if (m->mask[m->a[e]] != m->mask_id) {
      sum += m->a[e + 1u];
    }
  }
  limit = total = sum + esc;
#if PPMD_I
  if (limit > st->range) {
    limit = st->range;
  }
#endif
  at = pd_threshold(st, limit);
  if (at >= limit) {
    DFAIL(st, GCOMP_ERR_CORRUPT, PPMD_NAME ": a code outside its range");
    return;
  }
  if (at >= sum) {
    pd_take(st, sum, limit - sum);
    s->sum = (uint16_t)(s->sum + total);
    pm_mask_all(m, list, n);
    return; /* still D_ESCAPED */
  }
  sum = 0;
  for (e = list;; e += PM_ENTRY) {
    if (m->mask[m->a[e]] != m->mask_id) {
      const uint32_t f = m->a[e + 1u];
      if (at < sum + f) {
        pd_take(st, sum, f);
        break;
      }
      sum += f;
    }
  }
  st->symbol = m->a[e];
  pm_masked_hit(m, s, e);
  st->stage = D_EMIT_ESC;
}

static pd_run_t pd_run(pd_t * st, pd_io_t * io) {
  for (;;) {
    switch (st->stage) {
    case D_DONE:
      return R_DONE;
    case D_FAILED:
      return R_ERROR;
    case D_START:
      while (st->started < RC_START) {
        if (io->in == io->end) {
          return R_NEED_INPUT;
        }
        if (!PPMD_I && st->started == 0 && *io->in != 0) {
          DFAIL(st, GCOMP_ERR_CORRUPT,
              PPMD_NAME ": the stream does not start with a zero byte");
          return R_ERROR;
        }
        st->code = (st->code << 8) | *io->in++;
        st->in_total++;
        st->started++;
      }
      if (st->code == 0xFFFFFFFFu) {
        DFAIL(st, GCOMP_ERR_CORRUPT, PPMD_NAME ": a code outside its range");
        return R_ERROR;
      }
      st->stage = D_SYMBOL;
      break;
    case D_SYMBOL:
      if (st->produced == st->size) {
        if (st->code != 0) {
          DFAIL(st, GCOMP_ERR_CORRUPT,
              PPMD_NAME ": the stream does not end where its size says");
          return R_ERROR;
        }
        st->stage = D_DONE;
        break;
      }
      pd_first(st);
      break;
    case D_EMIT:
    case D_EMIT_ESC:
      if (st->max_out != 0 && st->produced >= st->max_out) {
        DFAIL(st, GCOMP_ERR_LIMIT,
            PPMD_NAME ": decompressed output exceeds the limit");
        return R_ERROR;
      }
      if (io->out->used == io->out->size) {
        return R_NEED_OUTPUT;
      }
      ((uint8_t *)io->out->data)[io->out->used++] = st->symbol;
      st->produced++;
      st->stage = st->stage == D_EMIT ? D_FOUND : D_FOUND_ESC;
      break;
    case D_FOUND:
      if (!pd_normalize(st, io)) {
        return R_NEED_INPUT;
      }
      pm_next(&st->m);
      st->stage = D_SYMBOL;
      break;
    case D_FOUND_ESC:
      if (!pd_normalize(st, io)) {
        return R_NEED_INPUT;
      }
      pm_update(&st->m);
      pm_unmask(&st->m);
      st->stage = D_SYMBOL;
      break;
    case D_ESCAPED: {
      const unsigned n0 = ctx_count(&st->m, st->m.cur);
      if (!pd_normalize(st, io)) {
        return R_NEED_INPUT;
      }
      if (!pm_shorter(&st->m)) {
        /* escaped from every context: the end mark */
        if (st->size != PPMD_SIZE_UNKNOWN) {
          DFAIL(st, GCOMP_ERR_CORRUPT,
              PPMD_NAME ": the stream ends before its size");
          return R_ERROR;
        }
        if (st->code != 0) {
          DFAIL(st, GCOMP_ERR_CORRUPT,
              PPMD_NAME ": damage at the end of the stream");
          return R_ERROR;
        }
        st->stage = D_DONE;
        break;
      }
      pd_masked(st, n0);
      break;
    }
    }
  }
}

static gcomp_status_t pd_init(gcomp_registry_t * registry,
    gcomp_options_t * options, gcomp_decoder_t * decoder) {
  const gcomp_allocator_t * alloc;
  const char * wrong;
  unsigned order;
  uint32_t memory;
  pd_t * st;
  if (!registry) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_INVALID_ARG, "registry must be non-NULL");
  }
  wrong = ppmd_read_options(options, &order, &memory);
  if (wrong) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_INVALID_ARG, "%s", wrong);
  }
  if (gcomp_limits_check_memory(memory, gcomp_limits_read_memory_max(options, 0))
      != GCOMP_OK) {
    return gcomp_decoder_set_error(decoder, GCOMP_ERR_LIMIT,
        PPMD_NAME ": the model exceeds limits.max_memory_bytes");
  }
  alloc = gcomp_registry_get_allocator(registry);
  st = gcomp_calloc(alloc, 1, sizeof(*st));
  if (!st) {
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_MEMORY, PPMD_NAME ": out of memory");
  }
  if (!pm_alloc(&st->m, alloc, memory)) {
    gcomp_free(alloc, st);
    return gcomp_decoder_set_error(
        decoder, GCOMP_ERR_MEMORY, PPMD_NAME ": out of memory");
  }
  st->pub = decoder;
  st->alloc = alloc;
  st->max_out =
      gcomp_limits_read_output_max(options, GCOMP_DEFAULT_MAX_OUTPUT_BYTES);
  st->max_ratio = gcomp_limits_read_expansion_ratio_max(
      options, GCOMP_PPMD_MAX_EXPANSION_RATIO);
  st->size = PPMD_SIZE_UNKNOWN;
#if PPMD_I
  st->m.cut_off = ppmd_read_cut_off(options);
#else
  if (options) {
    (void)gcomp_options_get_uint64(
        options, PPMD_NAME ".uncompressed_size", &st->size);
  }
#endif
  st->m.order = order;
  pm_tables(&st->m);
  decoder->method_state = st;
  pd_restart(st);
  return GCOMP_OK;
}

static void pd_destroy(gcomp_decoder_t * decoder) {
  pd_t * st;
  if (!decoder || !decoder->method_state) {
    return;
  }
  st = decoder->method_state;
  gcomp_free(st->alloc, st->m.block);
  gcomp_free(st->alloc, st);
  decoder->method_state = NULL;
}

static gcomp_status_t pd_reset(gcomp_decoder_t * decoder) {
  if (!decoder || !decoder->method_state) {
    return GCOMP_ERR_INVALID_ARG;
  }
  pd_restart(decoder->method_state);
  decoder->last_error = GCOMP_OK;
  decoder->error_detail[0] = '\0';
  return GCOMP_OK;
}

static gcomp_status_t pd_update(gcomp_decoder_t * decoder,
    gcomp_buffer_t * input, gcomp_buffer_t * output) {
  pd_t * st = decoder->method_state;
  static const uint8_t none = 0;
  pd_io_t io;
  pd_run_t r;
  if (!st) {
    return GCOMP_ERR_INVALID_ARG;
  }
  if (st->stage == D_FAILED) {
    return st->err;
  }
  io.in = io.end = &none;
  if (input->data) {
    io.in = (const uint8_t *)input->data + input->used;
    io.end = (const uint8_t *)input->data + input->size;
  }
  io.out = output;
  r = pd_run(st, &io);
  if (input->data) {
    input->used = (size_t)(io.in - (const uint8_t *)input->data);
  }
  if (r == R_ERROR) {
    return st->err;
  }
  if (gcomp_limits_check_expansion_ratio(st->in_total, st->produced,
          st->max_ratio) != GCOMP_OK) {
    return DFAIL(
        st, GCOMP_ERR_LIMIT, PPMD_NAME ": expansion ratio exceeds the limit");
  }
  return GCOMP_OK;
}

static gcomp_status_t pd_finish(
    gcomp_decoder_t * decoder, gcomp_buffer_t * output) {
  pd_t * st = decoder->method_state;
  static const uint8_t none = 0;
  pd_io_t io;
  if (!st) {
    return GCOMP_ERR_INVALID_ARG;
  }
  if (st->stage == D_FAILED) {
    return st->err;
  }
  io.in = io.end = &none;
  io.out = output;
  switch (pd_run(st, &io)) {
  case R_DONE:
    return GCOMP_OK;
  case R_NEED_OUTPUT:
    return GCOMP_ERR_LIMIT;
  case R_ERROR:
    return st->err;
  case R_NEED_INPUT:
  default:
    return DFAIL(st, GCOMP_ERR_CORRUPT, PPMD_NAME ": truncated stream");
  }
}

/* ---- the encoder --------------------------------------------------------------------- */

typedef struct {
  gcomp_encoder_t * pub;
  const gcomp_allocator_t * alloc;
  uint8_t * out; /* coded bytes the caller has not had room for */
  size_t out_len, out_cap, out_pos;
  uint32_t range;
#if PPMD_I
  uint32_t low;
#else
  uint64_t low;     /* 32 bits and a carry */
  uint64_t pending; /* bytes held back, in case a carry reaches them */
  uint8_t held;     /* the first of those; the others are 0xFF */
  int end_mark;
#endif
  int ended, oom;
  pm_t m;
} pe_t;

/** How much may wait to be handed over before more input is taken. */
#define PE_WAITING 4096u

static void pe_restart(pe_t * e) {
  e->out_len = e->out_pos = 0;
  e->range = 0xFFFFFFFFu;
  e->low = 0;
#if !PPMD_I
  e->pending = 1;
  e->held = 0;
#endif
  e->ended = e->oom = 0;
  pm_begin(&e->m);
}

static inline void pe_byte(pe_t * e, uint8_t b) {
  if (e->out_len == e->out_cap) {
    const size_t cap = e->out_cap ? e->out_cap * 2u : 2u * PE_WAITING;
    uint8_t * p = gcomp_realloc(e->alloc, e->out, cap);
    if (!p) {
      e->oom = 1;
      return;
    }
    e->out = p;
    e->out_cap = cap;
  }
  e->out[e->out_len++] = b;
}

#if PPMD_I
static inline void pe_shift(pe_t * e) {
  pe_byte(e, (uint8_t)(e->low >> 24));
  e->low <<= 8;
}

static inline void pe_normalize(pe_t * e) {
  for (;;) {
    if ((e->low ^ (e->low + e->range)) >= RC_TOP) {
      if (e->range >= RC_BOTTOM) {
        return;
      }
      e->range = (0u - e->low) & (RC_BOTTOM - 1u);
    }
    pe_shift(e);
    e->range <<= 8;
  }
}
#else
static inline void pe_shift(pe_t * e) {
  if ((uint32_t)e->low < 0xFF000000u || (e->low >> 32) != 0) {
    const uint8_t carry = (uint8_t)(e->low >> 32);
    uint8_t b = e->held;
    do {
      pe_byte(e, (uint8_t)(b + carry));
      b = 0xFF;
    } while (--e->pending != 0);
    e->held = (uint8_t)((uint32_t)e->low >> 24);
  }
  e->pending++;
  e->low = (uint64_t)((uint32_t)e->low & 0x00FFFFFFu) << 8;
}

static inline void pe_normalize(pe_t * e) {
  while (e->range < RC_TOP) {
    e->range <<= 8;
    pe_shift(e);
  }
}
#endif

static inline void pe_put(
    pe_t * e, uint32_t start, uint32_t width, uint32_t total) {
  e->range /= total;
  e->low += start * e->range;
  e->range *= width;
}

/** Code a byte, or the end mark for -1. */
static void pe_symbol(pe_t * e, int sym) {
  pm_t * m = &e->m;
  const uint32_t c = m->cur;
  const unsigned n = ctx_count(m, c);
  if (n == 1u) {
    uint16_t * p = pm_bin(m, c);
    const uint32_t bound = (e->range >> PM_BIN_BITS) * *p;
    if (m->a[ctx_single(c)] == sym) {
      e->range = bound;
      pe_normalize(e);
      pm_bin_hit(m, c, p);
      pm_next(m);
      return;
    }
    e->low += bound;
#if PPMD_I
    e->range &= ~((1u << PM_BIN_BITS) - 1u);
#endif
    e->range -= bound;
    pm_bin_miss(m, c, p);
  }
  else {
    const uint32_t list = ctx_list(m, c);
    uint32_t total = ctx_total(m, c), sum = 0, at = list;
    unsigned i;
#if PPMD_I
    /* The range is at least 32768 here, and 256 frequencies of at most
     * PM_MAX_FREQ add up to less: only the escape's share is ever cut. */
    if (total > e->range) {
      total = e->range;
    }
#endif
    for (i = 0; i < n; i++, at += PM_ENTRY) {
      const uint32_t f = m->a[at + 1u];
      if (m->a[at] == sym) {
        pe_put(e, sum, f, total);
        pe_normalize(e);
        pm_hit(m, c, list, at);
        pm_next(m);
        return;
      }
      sum += f;
    }
    pe_put(e, sum, total - sum, total);
    pm_miss(m, list, n);
  }
  for (;;) {
    const unsigned n0 = ctx_count(m, m->cur);
    uint32_t list, esc, sum = 0, before = 0, width = 0, total, limit, at,
             found = 0;
    pm_see_t * s;
    unsigned i, count;
    pe_normalize(e);
    if (!pm_shorter(m)) {
      return; /* the end mark */
    }
    list = ctx_list(m, m->cur);
    count = ctx_count(m, m->cur);
    s = pm_see(m, n0, &esc);
    for (i = 0, at = list; i < count; i++, at += PM_ENTRY) {
      if (m->mask[m->a[at]] == m->mask_id) {
        continue;
      }
      if (m->a[at] == sym) {
        found = at;
        before = sum;
        width = m->a[at + 1u];
      }
      sum += m->a[at + 1u];
    }
    limit = total = sum + esc;
#if PPMD_I
    if (limit > e->range) {
      limit = e->range;
    }
#endif
    if (found != 0) {
      pe_put(e, before, width, limit);
      pe_normalize(e);
      pm_masked_hit(m, s, found);
      pm_update(m);
      pm_unmask(m);
      return;
    }
    pe_put(e, sum, limit - sum, limit);
    s->sum = (uint16_t)(s->sum + total);
    pm_mask_all(m, list, count);
  }
}

static gcomp_status_t pe_init(gcomp_registry_t * registry,
    gcomp_options_t * options, gcomp_encoder_t * encoder) {
  const gcomp_allocator_t * alloc;
  const char * wrong;
  unsigned order;
  uint32_t memory;
  pe_t * e;
  if (!registry) {
    return gcomp_encoder_set_error(
        encoder, GCOMP_ERR_INVALID_ARG, "registry must be non-NULL");
  }
  wrong = ppmd_read_options(options, &order, &memory);
  if (wrong) {
    return gcomp_encoder_set_error(
        encoder, GCOMP_ERR_INVALID_ARG, "%s", wrong);
  }
  if (gcomp_limits_check_memory(memory, gcomp_limits_read_memory_max(options, 0))
      != GCOMP_OK) {
    return gcomp_encoder_set_error(encoder, GCOMP_ERR_LIMIT,
        PPMD_NAME ": the model exceeds limits.max_memory_bytes");
  }
  alloc = gcomp_registry_get_allocator(registry);
  e = gcomp_calloc(alloc, 1, sizeof(*e));
  if (!e) {
    return gcomp_encoder_set_error(
        encoder, GCOMP_ERR_MEMORY, PPMD_NAME ": out of memory");
  }
  if (!pm_alloc(&e->m, alloc, memory)) {
    gcomp_free(alloc, e);
    return gcomp_encoder_set_error(
        encoder, GCOMP_ERR_MEMORY, PPMD_NAME ": out of memory");
  }
  e->pub = encoder;
  e->alloc = alloc;
#if PPMD_I
  e->m.cut_off = ppmd_read_cut_off(options);
#else
  e->end_mark = 1;
  if (options) {
    (void)gcomp_options_get_bool(options, PPMD_NAME ".end_mark", &e->end_mark);
  }
#endif
  e->m.order = order;
  pm_tables(&e->m);
  encoder->method_state = e;
  pe_restart(e);
  return GCOMP_OK;
}

static void pe_destroy(gcomp_encoder_t * encoder) {
  pe_t * e;
  if (!encoder || !encoder->method_state) {
    return;
  }
  e = encoder->method_state;
  gcomp_free(e->alloc, e->m.block);
  gcomp_free(e->alloc, e->out);
  gcomp_free(e->alloc, e);
  encoder->method_state = NULL;
}

static gcomp_status_t pe_reset(gcomp_encoder_t * encoder) {
  if (!encoder || !encoder->method_state) {
    return GCOMP_ERR_INVALID_ARG;
  }
  pe_restart(encoder->method_state);
  encoder->last_error = GCOMP_OK;
  encoder->error_detail[0] = '\0';
  return GCOMP_OK;
}

/** Hand over what is waiting, as far as there is room. */
static void pe_drain(pe_t * e, gcomp_buffer_t * output) {
  size_t n = e->out_len - e->out_pos;
  if (n > output->size - output->used) {
    n = output->size - output->used;
  }
  if (n != 0) {
    memcpy((uint8_t *)output->data + output->used, e->out + e->out_pos, n);
    output->used += n;
    e->out_pos += n;
  }
  if (e->out_pos == e->out_len) {
    e->out_pos = e->out_len = 0;
  }
}

static gcomp_status_t pe_update(gcomp_encoder_t * encoder,
    gcomp_buffer_t * input, gcomp_buffer_t * output) {
  pe_t * e = encoder->method_state;
  if (!e) {
    return GCOMP_ERR_INVALID_ARG;
  }
  if (e->ended) {
    return gcomp_encoder_set_error(encoder, GCOMP_ERR_INVALID_ARG,
        PPMD_NAME ": encoder update after finish");
  }
  while (!e->oom) {
    if (input->used == input->size || e->out_len - e->out_pos >= PE_WAITING) {
      pe_drain(e, output);
      if (input->used == input->size || e->out_len - e->out_pos >= PE_WAITING) {
        return GCOMP_OK;
      }
    }
    pe_symbol(e, ((const uint8_t *)input->data)[input->used++]);
  }
  return gcomp_encoder_set_error(
      encoder, GCOMP_ERR_MEMORY, PPMD_NAME ": out of memory");
}

static gcomp_status_t pe_finish(
    gcomp_encoder_t * encoder, gcomp_buffer_t * output) {
  pe_t * e = encoder->method_state;
  if (!e) {
    return GCOMP_ERR_INVALID_ARG;
  }
  if (!e->ended && !e->oom) {
    unsigned i;
#if !PPMD_I
    if (e->end_mark)
#endif
      pe_symbol(e, -1);
    for (i = 0; i < RC_START; i++) {
      pe_shift(e);
    }
    e->ended = 1;
  }
  if (e->oom) {
    return gcomp_encoder_set_error(
        encoder, GCOMP_ERR_MEMORY, PPMD_NAME ": out of memory");
  }
  pe_drain(e, output);
  return e->out_len != 0 ? GCOMP_ERR_LIMIT : GCOMP_OK;
}

/* ---- creating them ---------------------------------------------------------------------- */

static gcomp_status_t ppmd_create_encoder(gcomp_registry_t * registry,
    gcomp_options_t * options, gcomp_encoder_t ** encoder_out) {
  gcomp_status_t status;
  if (!encoder_out || !*encoder_out) {
    return GCOMP_ERR_INVALID_ARG;
  }
  status = pe_init(registry, options, *encoder_out);
  if (status != GCOMP_OK) {
    return status;
  }
  (*encoder_out)->update_fn = pe_update;
  (*encoder_out)->finish_fn = pe_finish;
  (*encoder_out)->reset_fn = pe_reset;
  return GCOMP_OK;
}

static gcomp_status_t ppmd_create_decoder(gcomp_registry_t * registry,
    gcomp_options_t * options, gcomp_decoder_t ** decoder_out) {
  gcomp_status_t status;
  if (!decoder_out || !*decoder_out) {
    return GCOMP_ERR_INVALID_ARG;
  }
  status = pd_init(registry, options, *decoder_out);
  if (status != GCOMP_OK) {
    return status;
  }
  (*decoder_out)->update_fn = pd_update;
  (*decoder_out)->finish_fn = pd_finish;
  (*decoder_out)->reset_fn = pd_reset;
  return GCOMP_OK;
}
