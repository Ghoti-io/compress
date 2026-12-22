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
 * @file ppmd_model_body.h
 *
 * The PPMd model, written once and included for each variant with PPMD_I as 0
 * (variant H, 7z's) or 1 (variant I revision 1, ZIP method 98's). It is not a
 * header in the usual sense: it defines static functions, and has no include
 * guard because each of the two sources includes it.
 *
 * **What it is.** A tree of contexts, each holding the symbols seen after some
 * string of at most `order` bytes with a frequency for each, in one arena of a
 * size both sides agree on. A symbol is coded in the longest context that
 * matches, by escaping to shorter ones until one holds it; then the longer ones
 * learn it. When the arena fills, H starts again, and I either starts again or
 * cuts the tree back.
 *
 * **Why the arena is laid out by hand.** When an allocation fails decides when
 * the model restarts, so it is part of the format: the free lists, the order
 * blocks go on and come off them, and when neighbours are joined all have to be
 * the same on both sides. Records are therefore kept at their byte positions in
 * one block, 12-byte units, and links are positions in it.
 *
 *   context: 0 count (H: u16; I: u8 count - 1, u8 flags), 2 total u16,
 *            4 position of its entries, 8 position of the next shorter context
 *   entry:   0 symbol, 1 frequency, 2 link u32. A context of one symbol holds
 *            its entry in itself, at 2.
 *   free:    0 all ones, 4 next free block, 8 size in units
 *
 * All ones is no live record: a frequency never reaches 255, H's counts stop at
 * 256 and I's flags at 0x1C.
 *
 * **Where this came from.** The format has no published specification beyond
 * its public-domain implementations. One person read 7-Zip's public-domain C
 * files and wrote a prose description with no code in it; this file was written
 * by another from that description, and checked against 7-Zip's own archives,
 * whose streams the encoder reproduces byte for byte. Its author has not read
 * the source.
 */

#if !defined(PPMD_I)
#error "define PPMD_I before including ppmd_model_body.h"
#endif

#include <ghoti.io/compress/macros.h>

#include "../../core/alloc_internal.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PM_UNIT 12u
#define PM_ENTRY 6u
#define PM_CLASSES 38u
/** The most units one block holds. */
#define PM_MAX_UNITS 128u
/** A frequency above this has its context rescaled. */
#define PM_MAX_FREQ 124u
/** Contexts are at most this deep in either variant. */
#define PM_MAX_ORDER 64u
/** Probabilities of a one-symbol context are out of 1 << PM_BIN_BITS. */
#define PM_BIN_BITS 14u
#define PM_FREE_MARK 0xFFFFFFFFu

#if PPMD_I
#define PM_BIN_ROWS 25u
#define PM_SEE_ROWS 24u
#define PM_SEE_COLS 32u
#define PM_SINGLE_MAX 196u
#define PM_GLUE_EVERY 8192u
#define PM_FLAG_RESCALED 0x04u
#define PM_FLAG_HIGH 0x08u
#define PM_FLAG_AFTER_HIGH 0x10u
#else
#define PM_BIN_ROWS 128u
#define PM_SEE_ROWS 25u
#define PM_SEE_COLS 16u
#define PM_SINGLE_MAX 128u
#define PM_GLUE_EVERY 255u
#endif

/** An estimator of how often a context is escaped from. */
typedef struct {
  uint16_t sum;
  uint8_t shift;
  uint8_t countdown;
} pm_see_t;

typedef struct {
  uint8_t * a;     /* the arena; every uint32_t position below is into it */
  uint8_t * block; /* what was allocated for it */
  uint32_t size;
  unsigned order;
#if PPMD_I
  unsigned cut_off; /* restore by cutting the tree back, not by restarting */
#endif

  uint32_t text, units, low, high; /* the text's end, where units start, and
                                      the gap between the two ends of them */
  uint32_t glue;                   /* counts down to the next joining */
  uint32_t free[PM_CLASSES];
#if PPMD_I
  uint32_t blocks[PM_CLASSES]; /* how many are on each free list */
#endif

  uint32_t cur, longest; /* contexts */
  uint32_t last;         /* the entry last coded */
  unsigned deficit;      /* orders below the maximum */
  int32_t run, run0;
  unsigned success;
  unsigned init_esc;
#if !PPMD_I
  unsigned high_flag; /* 8 if the symbol before this one is high */
#endif

  uint8_t mask[256]; /* a symbol is masked when its byte is mask_id */
  uint8_t mask_id;

  uint16_t bin[PM_BIN_ROWS][64];
  pm_see_t see[PM_SEE_ROWS][PM_SEE_COLS];
  pm_see_t see_dummy;

  uint8_t class_units[PM_CLASSES];
  uint8_t units_class[PM_MAX_UNITS + 1u];
  uint8_t quant[260];
} pm_t;

/* ---- the arena ----------------------------------------------------------------- */

static inline uint16_t pm_u16(const pm_t * m, uint32_t p) {
  uint16_t v;
  memcpy(&v, m->a + p, sizeof(v));
  return v;
}

static inline uint32_t pm_u32(const pm_t * m, uint32_t p) {
  uint32_t v;
  memcpy(&v, m->a + p, sizeof(v));
  return v;
}

static inline void pm_set16(pm_t * m, uint32_t p, uint32_t v) {
  const uint16_t t = (uint16_t)v;
  memcpy(m->a + p, &t, sizeof(t));
}

static inline void pm_set32(pm_t * m, uint32_t p, uint32_t v) {
  memcpy(m->a + p, &v, sizeof(v));
}

static inline unsigned ctx_count(const pm_t * m, uint32_t c) {
#if PPMD_I
  return m->a[c] + 1u;
#else
  return pm_u16(m, c);
#endif
}

static inline void ctx_set_count(pm_t * m, uint32_t c, unsigned n) {
#if PPMD_I
  m->a[c] = (uint8_t)(n - 1u);
#else
  pm_set16(m, c, n);
#endif
}

static inline uint32_t ctx_total(const pm_t * m, uint32_t c) {
  return pm_u16(m, c + 2u);
}

static inline void ctx_set_total(pm_t * m, uint32_t c, uint32_t v) {
  pm_set16(m, c + 2u, v);
}

static inline uint32_t ctx_list(const pm_t * m, uint32_t c) {
  return pm_u32(m, c + 4u);
}

static inline void ctx_set_list(pm_t * m, uint32_t c, uint32_t list) {
  pm_set32(m, c + 4u, list);
}

static inline uint32_t ctx_shorter(const pm_t * m, uint32_t c) {
  return pm_u32(m, c + 8u);
}

/** The entry a one-symbol context holds in itself. */
static inline uint32_t ctx_single(uint32_t c) {
  return c + 2u;
}

static inline uint32_t ent_link(const pm_t * m, uint32_t e) {
  return pm_u32(m, e + 2u);
}

static inline void ent_set_link(pm_t * m, uint32_t e, uint32_t link) {
  pm_set32(m, e + 2u, link);
}

static inline void ent_copy(pm_t * m, uint32_t to, uint32_t from) {
  uint8_t t[PM_ENTRY];
  memcpy(t, m->a + from, PM_ENTRY);
  memcpy(m->a + to, t, PM_ENTRY);
}

static inline void ent_swap(pm_t * m, uint32_t x, uint32_t y) {
  uint8_t t[PM_ENTRY];
  memcpy(t, m->a + x, PM_ENTRY);
  ent_copy(m, x, y);
  memcpy(m->a + y, t, PM_ENTRY);
}

/** The entry of a symbol the list is known to hold. */
static inline uint32_t list_find(const pm_t * m, uint32_t list, uint8_t sym) {
  while (m->a[list] != sym) {
    list += PM_ENTRY;
  }
  return list;
}

#define PM_HIGH(sym) ((sym) >= 0x40u)

/** Units a list of n entries fills. */
static inline unsigned list_units(unsigned n) {
  return (n + 1u) / 2u;
}

/* ---- the allocator ------------------------------------------------------------- */

static inline void al_push(pm_t * m, unsigned k, uint32_t p) {
  pm_set32(m, p, PM_FREE_MARK);
  pm_set32(m, p + 4u, m->free[k]);
  pm_set32(m, p + 8u, m->class_units[k]);
  m->free[k] = p;
#if PPMD_I
  m->blocks[k]++;
#endif
}

static inline uint32_t al_pop(pm_t * m, unsigned k) {
  const uint32_t p = m->free[k];
  m->free[k] = pm_u32(m, p + 4u);
#if PPMD_I
  m->blocks[k]--;
#endif
  return p;
}

/** Return 1 to 128 units. A count that is no class's goes back as two blocks,
 * the short tail first. */
static void al_push_units(pm_t * m, uint32_t p, unsigned u) {
  unsigned k = m->units_class[u];
  if (m->class_units[k] != u) {
    unsigned head;
    k--;
    head = m->class_units[k];
    al_push(m, u - head - 1u, p + head * PM_UNIT);
  }
  al_push(m, k, p);
}

/** Keep the front of a block of class `from` as one of class `to`. */
static void al_split(pm_t * m, uint32_t p, unsigned from, unsigned to) {
  const unsigned keep = m->class_units[to];
  al_push_units(m, p + keep * PM_UNIT, m->class_units[from] - keep);
}

/** The unit at the start of the gap holds stale bytes: make sure that they do
 * not read as a free block. */
static inline void al_guard_gap(pm_t * m) {
  if (m->low != m->high) {
    pm_set32(m, m->low, 0);
  }
}

/** Join free blocks that touch, and put what results back on the lists. The
 * order of all of it decides later addresses, so it is part of the format. */
static void al_glue(pm_t * m) {
  uint32_t work = 0, p, next;
  unsigned k;
#if PPMD_I
  uint32_t tail = 0;
#endif
  m->glue = PM_GLUE_EVERY;
  al_guard_gap(m);
  for (k = 0; k < PM_CLASSES; k++) {
    for (p = m->free[k]; p != 0; p = next) {
      next = pm_u32(m, p + 4u);
#if PPMD_I
      /* in visiting order */
      if (tail != 0) {
        pm_set32(m, tail + 4u, p);
      }
      else {
        work = p;
      }
      tail = p;
      pm_set32(m, p + 4u, 0);
#else
      /* in the reverse of it */
      pm_set32(m, p + 4u, work);
      work = p;
#endif
    }
    m->free[k] = 0;
#if PPMD_I
    m->blocks[k] = 0;
#endif
  }
  for (p = work; p != 0; p = pm_u32(m, p + 4u)) {
    uint32_t units = pm_u32(m, p + 8u);
    if (units == 0) {
      continue; /* joined to one before it */
    }
    for (;;) {
      const uint32_t after = p + units * PM_UNIT;
      uint32_t more;
      if (pm_u32(m, after) != PM_FREE_MARK) {
        break;
      }
      more = pm_u32(m, after + 8u);
      if (more == 0) {
        break;
      }
#if !PPMD_I
      if (units + more >= 0x10000u) {
        break;
      }
#endif
      units += more;
      pm_set32(m, after + 8u, 0);
    }
    pm_set32(m, p + 8u, units);
  }
  /* Unlink what was joined to another before any block goes back: a block of
   * more than 128 units is cut up, and the marks for the pieces land on what
   * used to be the links of the blocks inside it. */
  for (p = work; p != 0; p = next) {
    next = pm_u32(m, p + 4u);
    while (next != 0 && pm_u32(m, next + 8u) == 0) {
      next = pm_u32(m, next + 4u);
    }
    pm_set32(m, p + 4u, next);
  }
  if (work != 0 && pm_u32(m, work + 8u) == 0) {
    work = pm_u32(m, work + 4u);
  }
  for (p = work; p != 0; p = next) {
    uint32_t units = pm_u32(m, p + 8u), at = p;
    next = pm_u32(m, p + 4u);
    while (units > PM_MAX_UNITS) {
      al_push(m, PM_CLASSES - 1u, at);
      at += PM_MAX_UNITS * PM_UNIT;
      units -= PM_MAX_UNITS;
    }
    al_push_units(m, at, units);
  }
}

/** The slow path: join, cut down a bigger block, or take from the text's end
 * of the arena. 0 when there is no room, which the caller answers by restarting
 * or cutting back. */
static uint32_t al_slow(pm_t * m, unsigned k) {
  const uint32_t bytes = m->class_units[k] * PM_UNIT;
  unsigned i;
  if (m->glue == 0) {
    al_glue(m);
    if (m->free[k] != 0) {
      return al_pop(m, k);
    }
  }
  for (i = k + 1u; i < PM_CLASSES; i++) {
    if (m->free[i] != 0) {
      const uint32_t p = al_pop(m, i);
      al_split(m, p, i, k);
      return p;
    }
  }
  m->glue--;
  if (m->units - m->text > bytes) {
    m->units -= bytes;
    return m->units;
  }
  return 0;
}

/** Room for a list of class k. */
static inline uint32_t al_list(pm_t * m, unsigned k) {
  const uint32_t bytes = m->class_units[k] * PM_UNIT;
  if (m->free[k] != 0) {
    return al_pop(m, k);
  }
  if (m->high - m->low >= bytes) {
    const uint32_t p = m->low;
    m->low += bytes;
    return p;
  }
  return al_slow(m, k);
}

/** Room for a context. Not the same order as a list: the gap comes first. */
static inline uint32_t al_context(pm_t * m) {
  if (m->high != m->low) {
    m->high -= PM_UNIT;
    return m->high;
  }
  if (m->free[0] != 0) {
    return al_pop(m, 0);
  }
  return al_slow(m, 0);
}

/** Cut a list from u units to v. It moves when a block of the smaller class is
 * free. */
static uint32_t al_shrink(pm_t * m, uint32_t list, unsigned u, unsigned v) {
  const unsigned from = m->units_class[u], to = m->units_class[v];
  if (from == to) {
    return list;
  }
  if (m->free[to] != 0) {
    const uint32_t p = al_pop(m, to);
    memcpy(m->a + p, m->a + list, (size_t)v * PM_UNIT);
    al_push(m, from, list);
    return p;
  }
  al_split(m, list, from, to);
  return list;
}

#if PPMD_I
/** Free one unit: at the very start of the units it goes to the text. */
static void al_free_unit(pm_t * m, uint32_t p) {
  if (p == m->units) {
    m->units += PM_UNIT;
  }
  else {
    al_push(m, 0, p);
  }
}
#endif

/* ---- starting ------------------------------------------------------------------- */

/** Every table that depends only on the variant. */
static void pm_tables(pm_t * m) {
  unsigned i, k = 0, u = 0, v, run;
  for (i = 0; i < PM_CLASSES; i++) {
    u += i < 4u ? 1u : i < 8u ? 2u : i < 12u ? 3u : 4u;
    m->class_units[i] = (uint8_t)u;
    for (; k <= u; k++) {
      m->units_class[k] = (uint8_t)i;
    }
  }
  /* 0, 1, 2, (3, 4) and then each value once more often than the one before */
#if PPMD_I
  v = 5;
#else
  v = 3;
#endif
  for (i = 0; i < v; i++) {
    m->quant[i] = (uint8_t)i;
  }
  for (run = 1; i < sizeof(m->quant); run++, v++) {
    for (k = 0; k < run && i < sizeof(m->quant); k++) {
      m->quant[i++] = (uint8_t)v;
    }
  }
}

/** Forget everything learned: the state a stream starts from. */
static void pm_restart(pm_t * m) {
  static const uint16_t base[8] = {
      15581, 7999, 22975, 18675, 25761, 23228, 26162, 24657};
  unsigned i, k;
  uint32_t root, list;

  memset(m->free, 0, sizeof(m->free));
#if PPMD_I
  memset(m->blocks, 0, sizeof(m->blocks));
#endif
  m->glue = 0;
  m->text = 0;
  m->units = m->size - m->size / 8u / PM_UNIT * 7u * PM_UNIT;
  m->high = root = m->size - PM_UNIT;
  list = m->units;
  m->low = list + PM_MAX_UNITS * PM_UNIT;

  m->deficit = m->order;
  m->run0 = m->run = -(int32_t)(m->order < 12u ? m->order : 12u) - 1;
  m->success = 0;

  ctx_set_count(m, root, 256);
#if PPMD_I
  m->a[root + 1u] = 0;
#endif
  ctx_set_total(m, root, 257);
  ctx_set_list(m, root, list);
  pm_set32(m, root + 8u, 0);
  for (i = 0; i < 256; i++) {
    m->a[list + i * PM_ENTRY] = (uint8_t)i;
    m->a[list + i * PM_ENTRY + 1u] = 1;
    ent_set_link(m, list + i * PM_ENTRY, 0);
  }
  m->cur = m->longest = root;
  m->last = list;

  for (i = 0; i < PM_BIN_ROWS; i++) {
#if PPMD_I
    static const uint8_t divisor[PM_BIN_ROWS] = {2, 3, 4, 5, 6, 7, 9, 12, 16,
        21, 27, 34, 42, 51, 61, 72, 84, 97, 111, 126, 142, 159, 177, 196, 216};
    const unsigned d = divisor[i];
#else
    const unsigned d = i + 2u;
#endif
    for (k = 0; k < 64; k++) {
      m->bin[i][k] = (uint16_t)((1u << PM_BIN_BITS) - base[k & 7u] / d);
    }
  }
  for (i = 0; i < PM_SEE_ROWS; i++) {
#if PPMD_I
    static const uint16_t start[PM_SEE_ROWS] = {56, 72, 88, 120, 168, 232, 312,
        408, 520, 648, 792, 952, 1128, 1320, 1528, 1752, 1992, 2248, 2520, 2808,
        3112, 3432, 3768, 4120};
    const pm_see_t s = {start[i], 3, 7};
#else
    const pm_see_t s = {(uint16_t)(8u * (5u * i + 10u)), 3, 4};
#endif
    for (k = 0; k < PM_SEE_COLS; k++) {
      m->see[i][k] = s;
    }
  }
}

/** Begin a stream. */
static void pm_begin(pm_t * m) {
  memset(m->mask, 0, sizeof(m->mask));
  m->mask_id = 1;
  m->init_esc = 0;
#if !PPMD_I
  m->high_flag = 0;
#endif
  m->see_dummy.sum = 0;
  m->see_dummy.shift = 7;
  m->see_dummy.countdown = 64;
  pm_restart(m);
}

/** Get the arena. Its front is padded so that its end, which the units are
 * measured from, is aligned. */
static int pm_alloc(pm_t * m, const gcomp_allocator_t * alloc, uint32_t size) {
  const uint32_t pad = (4u - (size & 3u)) & 3u;
  m->block = NULL;
  if ((size_t)size + pad < size) {
    return 0;
  }
  m->block = gcomp_malloc(alloc, (size_t)size + pad);
  if (!m->block) {
    return 0;
  }
  m->a = m->block + pad;
  m->size = size;
  return 1;
}

/* ---- rescaling -------------------------------------------------------------------- */

/** Halve the frequencies of the current context, the last coded entry first. */
static void pm_rescale(pm_t * m) {
  const uint32_t c = m->cur, list = ctx_list(m, c);
  const unsigned n = ctx_count(m, c), keep = m->deficit != 0;
  uint32_t esc, sum, e;
  unsigned i, f;
  uint8_t t[PM_ENTRY];

  if (m->last != list) {
    memcpy(t, m->a + m->last, PM_ENTRY);
    memmove(m->a + list + PM_ENTRY, m->a + list, m->last - list);
    memcpy(m->a + list, t, PM_ENTRY);
  }
  f = m->a[list + 1u];
  esc = ctx_total(m, c) - f;
  f = (f + 4u + keep) / 2u;
  m->a[list + 1u] = (uint8_t)f;
  sum = f;
  for (i = 1; i < n; i++) {
    e = list + i * PM_ENTRY;
    f = m->a[e + 1u];
    esc -= f;
    f = (f + keep) / 2u;
    m->a[e + 1u] = (uint8_t)f;
    sum += f;
    if (f > m->a[e - PM_ENTRY + 1u]) {
      uint32_t to = e;
      memcpy(t, m->a + e, PM_ENTRY);
      do {
        ent_copy(m, to, to - PM_ENTRY);
        to -= PM_ENTRY;
      } while (to != list && f > m->a[to - PM_ENTRY + 1u]);
      memcpy(m->a + to, t, PM_ENTRY);
    }
  }
  m->last = list;
  if (m->a[list + (n - 1u) * PM_ENTRY + 1u] == 0) {
    unsigned left = n;
    while (m->a[list + (left - 1u) * PM_ENTRY + 1u] == 0) {
      left--;
    }
    esc += n - left;
    ctx_set_count(m, c, left);
    if (left == 1u) {
      f = m->a[list + 1u];
#if PPMD_I
      f = (2u * f + esc - 1u) / esc;
      f = f > 41u ? 41u : f;
      m->a[c + 1u] = (uint8_t)((m->a[c + 1u] & PM_FLAG_AFTER_HIGH) |
          (PM_HIGH(m->a[list]) ? PM_FLAG_HIGH : 0u));
#else
      do {
        f = (f + 1u) / 2u;
        esc /= 2u;
      } while (esc > 1u);
#endif
      memcpy(t, m->a + list, PM_ENTRY);
      t[1] = (uint8_t)f;
      al_push(m, m->units_class[list_units(n)], list);
      m->last = ctx_single(c);
      memcpy(m->a + m->last, t, PM_ENTRY);
      return;
    }
    m->last = al_shrink(m, list, list_units(n), list_units(left));
    ctx_set_list(m, c, m->last);
  }
  ctx_set_total(m, c, sum + esc - esc / 2u);
#if PPMD_I
  m->a[c + 1u] |= PM_FLAG_RESCALED;
#endif
}

#if PPMD_I
/* ---- cutting back (variant I) ------------------------------------------------------ */

/** Recompute a context's total and flags, halving its frequencies if asked, its
 * list having had `old` units. */
static void pm_refresh(pm_t * m, uint32_t c, unsigned old, unsigned scale) {
  const unsigned n = ctx_count(m, c);
  const uint32_t list = al_shrink(m, ctx_list(m, c), old, list_units(n));
  uint32_t esc = ctx_total(m, c), sum = 0;
  unsigned flags = m->a[c + 1u], i;
  ctx_set_list(m, c, list);
  if (esc >= 0x8000u) {
    scale = 1;
  }
  flags &= PM_FLAG_AFTER_HIGH | (scale ? PM_FLAG_RESCALED : 0u);
  for (i = 0; i < n; i++) {
    const uint32_t e = list + i * PM_ENTRY;
    unsigned f = m->a[e + 1u];
    esc -= f;
    f = (f + scale) >> scale;
    m->a[e + 1u] = (uint8_t)f;
    sum += f;
    if (PM_HIGH(m->a[e])) {
      flags |= PM_FLAG_HIGH;
    }
  }
  ctx_set_total(m, c, sum + ((esc + scale) >> scale));
  m->a[c + 1u] = (uint8_t)flags;
}

/** Make a context whose list is down to one entry a one-symbol context. The
 * list's block is the caller's to free. */
static void pm_to_single(pm_t * m, uint32_t c, uint32_t list) {
  const uint32_t e = ctx_single(c);
  ctx_set_count(m, c, 1);
  m->a[c + 1u] = (uint8_t)((m->a[c + 1u] & PM_FLAG_AFTER_HIGH) |
      (PM_HIGH(m->a[list]) ? PM_FLAG_HIGH : 0u));
  ent_copy(m, e, list);
  m->a[e + 1u] = (uint8_t)((m->a[e + 1u] + 11u) >> 3);
}

/** Cut the deepest contexts below `c`, which is `depth` symbols long. Its
 * position, or 0 if nothing of it is left. Goes as deep as the order, which is
 * at most 16. */
static uint32_t pm_cut(pm_t * m, uint32_t c, unsigned depth) {
  const unsigned n = ctx_count(m, c);
  unsigned units, k, i, left;
  uint32_t list, mark;

  if (n == 1u) {
    const uint32_t e = ctx_single(c);
    uint32_t link = ent_link(m, e);
    if (link >= m->units) {
      link = depth < m->order ? pm_cut(m, link, depth + 1u) : 0;
      ent_set_link(m, e, link);
      if (link != 0 || depth <= 9u) {
        return c;
      }
    }
    al_free_unit(m, c);
    return 0;
  }

  units = list_units(n);
  k = m->units_class[units];
  list = ctx_list(m, c);
  if (list - m->units <= 16384u && m->free[k] != 0 && m->free[k] >= list) {
    /* move it away from the text, which wants the room */
    const uint32_t p = al_pop(m, k);
    memcpy(m->a + p, m->a + list, (size_t)units * PM_UNIT);
    if (list == m->units) {
      m->units += m->class_units[k] * PM_UNIT;
    }
    else {
      al_push(m, k, list);
    }
    list = p;
    ctx_set_list(m, c, list);
  }

  mark = list + (n - 1u) * PM_ENTRY;
  left = n;
  for (i = n; i-- > 0;) {
    const uint32_t e = list + i * PM_ENTRY;
    const uint32_t link = ent_link(m, e);
    if (link < m->units) {
      if (depth == 0) {
        ent_swap(m, e, mark);
        ent_set_link(m, mark, 0);
      }
      else {
        ent_copy(m, e, mark);
      }
      mark -= PM_ENTRY;
      left--;
    }
    else {
      ent_set_link(
          m, e, depth < m->order ? pm_cut(m, link, depth + 1u) : 0);
    }
  }
  if (depth == 0 || left == n) {
    return c;
  }
  if (left == 0) {
    al_push(m, k, list);
    al_free_unit(m, c);
    return 0;
  }
  if (left == 1u) {
    pm_to_single(m, c, list);
    al_push(m, k, list);
    return c;
  }
  ctx_set_count(m, c, left);
  pm_refresh(m, c, units, ctx_total(m, c) > 16u * (left - 1u));
  return c;
}

/** Give the free blocks at the start of the units to the text. */
static void pm_expand_text(pm_t * m) {
  uint32_t taken[PM_CLASSES];
  unsigned k;
  memset(taken, 0, sizeof(taken));
  al_guard_gap(m);
  while (pm_u32(m, m->units) == PM_FREE_MARK) {
    const uint32_t p = m->units, units = pm_u32(m, p + 8u);
    pm_set32(m, p + 8u, 0);
    taken[m->units_class[units]]++;
    m->units += units * PM_UNIT;
  }
  for (k = 0; k < PM_CLASSES; k++) {
    uint32_t p = m->free[k], before = 0;
    m->blocks[k] -= taken[k];
    while (taken[k] != 0) {
      const uint32_t next = pm_u32(m, p + 4u);
      if (pm_u32(m, p + 8u) != 0) {
        before = p;
      }
      else {
        taken[k]--;
        if (before != 0) {
          pm_set32(m, before + 4u, next);
        }
        else {
          m->free[k] = next;
        }
      }
      p = next;
    }
  }
}

static uint32_t pm_used(const pm_t * m) {
  uint32_t used = m->size - (m->high - m->low) - (m->units - m->text);
  unsigned k;
  for (k = 0; k < PM_CLASSES; k++) {
    used -= m->blocks[k] * m->class_units[k] * PM_UNIT;
  }
  return used;
}

/** The arena is full: undo the update that found it so in the contexts from
 * the longest to `failed`, and restart or cut back. */
static void pm_restore(pm_t * m, uint32_t failed) {
  uint32_t c;
  m->text = 0;
  for (c = m->longest; c != failed; c = ctx_shorter(m, c)) {
    const unsigned n = ctx_count(m, c) - 1u;
    if (n == 1u) {
      const uint32_t list = ctx_list(m, c);
      pm_to_single(m, c, list);
      al_free_unit(m, list);
    }
    else {
      ctx_set_count(m, c, n);
      pm_refresh(m, c, list_units(n + 1u), 0);
    }
  }
  for (; c != m->cur; c = ctx_shorter(m, c)) {
    const unsigned n = ctx_count(m, c);
    if (n == 1u) {
      const uint32_t e = ctx_single(c);
      m->a[e + 1u] = (uint8_t)((m->a[e + 1u] + 1u) >> 1);
    }
    else {
      ctx_set_total(m, c, ctx_total(m, c) + 4u);
      if (ctx_total(m, c) > 124u + 4u * n) {
        pm_refresh(m, c, list_units(n), 1);
      }
    }
  }
  if (!m->cut_off || pm_used(m) < m->size / 2u) {
    pm_restart(m);
    return;
  }
  while (ctx_shorter(m, m->longest) != 0) {
    m->longest = ctx_shorter(m, m->longest);
  }
  {
    /* Every pass takes a level off the tree, so more passes than there are
     * levels cannot help; the count only keeps a mistake from hanging. */
    unsigned passes = 0;
    do {
      (void)pm_cut(m, m->longest, 0);
      pm_expand_text(m);
      if (++passes > PM_MAX_ORDER) {
        pm_restart(m);
        return;
      }
    } while (pm_used(m) > 3u * (m->size / 4u));
  }
  m->glue = 0;
  m->deficit = m->order;
  m->cur = m->longest;
}
#endif

/* ---- learning a symbol ---------------------------------------------------------------- */

/** Turn entry `e` of context `c`, whose link is into the text, into real
 * contexts: one for each order that shares the link. `pending` says whether e
 * itself takes one, and `credited` (variant I) is e's fellow in the next shorter
 * context when that has had its credit. The longest made, or 0 for no room. */
static uint32_t pm_build(
    pm_t * m, uint32_t e, uint32_t c, int pending, uint32_t credited) {
  uint32_t stack[PM_MAX_ORDER + 2u];
  unsigned waiting = 0, freq;
  const uint32_t text = ent_link(m, e);
  const uint8_t sym = m->a[e], next = m->a[text];
  uint32_t base = 0;
#if !PPMD_I
  (void)credited;
#endif

  if (pending) {
    stack[waiting++] = e;
  }
  while (ctx_shorter(m, c) != 0) {
    uint32_t s;
    c = ctx_shorter(m, c);
#if PPMD_I
    if (credited != 0) {
      s = credited;
      credited = 0;
    }
    else
#endif
        if (ctx_count(m, c) != 1u) {
      s = list_find(m, ctx_list(m, c), sym);
#if PPMD_I
      if (m->a[s + 1u] < 115u) {
        m->a[s + 1u]++;
        ctx_set_total(m, c, ctx_total(m, c) + 1u);
      }
#endif
    }
    else {
      s = ctx_single(c);
#if PPMD_I
      if (m->a[s + 1u] < 24u && ctx_count(m, ctx_shorter(m, c)) == 1u) {
        m->a[s + 1u]++;
      }
#endif
    }
    if (ent_link(m, s) != text) {
      base = ent_link(m, s);
      break;
    }
    stack[waiting++] = s;
  }
  if (base == 0) {
    base = c;
  }
  if (waiting == 0) {
    return base;
  }

  if (ctx_count(m, base) == 1u) {
    freq = m->a[ctx_single(base) + 1u];
  }
  else {
    const uint32_t s = list_find(m, ctx_list(m, base), next);
    const uint32_t f = m->a[s + 1u] - 1u;
    const uint32_t rest =
        ctx_total(m, base) - ctx_count(m, base) - f + (PPMD_I ? 1u : 0u);
    if (2u * f <= rest) {
      freq = 1u + (5u * f > rest);
    }
    else {
#if PPMD_I
      freq = 1u + (f + 2u * rest - 3u) / rest;
#else
      freq = 2u + (2u * f + rest - 1u) / (2u * rest);
#endif
    }
  }
  do {
    const uint32_t n = al_context(m);
    if (n == 0) {
      return 0;
    }
    ctx_set_count(m, n, 1);
#if PPMD_I
    m->a[n + 1u] = (uint8_t)((PM_HIGH(sym) ? PM_FLAG_AFTER_HIGH : 0u) |
        (PM_HIGH(next) ? PM_FLAG_HIGH : 0u));
#endif
    m->a[ctx_single(n)] = next;
    m->a[ctx_single(n) + 1u] = (uint8_t)freq;
    ent_set_link(m, ctx_single(n), text + 1u);
    pm_set32(m, n + 8u, base);
    ent_set_link(m, stack[--waiting], n);
    base = n;
  } while (waiting != 0);
  return base;
}

#if PPMD_I
/** The last entry's link was cut away: point it, and its fellows in shorter
 * contexts that lost theirs, at the text, and find the context to go to. */
static uint32_t pm_reduce(pm_t * m, uint32_t credited) {
  const uint32_t e = m->last, text = m->text;
  const uint8_t sym = m->a[e];
  uint32_t c = m->cur, s;
  ent_set_link(m, e, text);
  m->deficit++;
  for (;;) {
    if (ctx_shorter(m, c) == 0) {
      return c;
    }
    c = ctx_shorter(m, c);
    if (credited != 0) {
      s = credited;
      credited = 0;
    }
    else if (ctx_count(m, c) != 1u) {
      s = list_find(m, ctx_list(m, c), sym);
      if (m->a[s + 1u] < 115u) {
        m->a[s + 1u] = (uint8_t)(m->a[s + 1u] + 2u);
        ctx_set_total(m, c, ctx_total(m, c) + 2u);
      }
    }
    else {
      s = ctx_single(c);
      if (m->a[s + 1u] < 32u) {
        m->a[s + 1u]++;
      }
    }
    if (ent_link(m, s) != 0) {
      break;
    }
    ent_set_link(m, s, text);
    m->deficit++;
  }
  if (ent_link(m, s) <= text) {
    const uint32_t built = pm_build(m, s, c, 1, 0);
    ent_set_link(m, s, built);
  }
  if (m->deficit == 1u && m->cur == m->longest) {
    ent_set_link(m, e, ent_link(m, s));
    m->text--;
  }
  return ent_link(m, s);
}
#endif

/** No room: start again (H), or restore (I) with `failed` as the context the
 * update got to. */
static inline void pm_no_room(pm_t * m, uint32_t failed) {
#if PPMD_I
  pm_restore(m, failed);
#else
  (void)failed;
  pm_restart(m);
#endif
}

/** Everything the model learns from the symbol just coded. */
static void pm_update(pm_t * m) {
  const uint32_t c = m->cur, e = m->last;
  const uint8_t sym = m->a[e];
  const uint32_t freq = m->a[e + 1u];
  uint32_t link = ent_link(m, e), credited = 0, next, added, k;

  if (freq < 31u && ctx_shorter(m, c) != 0) {
    const uint32_t up = ctx_shorter(m, c);
    if (ctx_count(m, up) == 1u) {
      credited = ctx_single(up);
      if (m->a[credited + 1u] < 32u) {
        m->a[credited + 1u]++;
      }
    }
    else {
      const uint32_t list = ctx_list(m, up);
      credited = list_find(m, list, sym);
      if (credited != list &&
          m->a[credited + 1u] >= m->a[credited - PM_ENTRY + 1u]) {
        ent_swap(m, credited, credited - PM_ENTRY);
        credited -= PM_ENTRY;
      }
      if (m->a[credited + 1u] < 115u) {
        m->a[credited + 1u] = (uint8_t)(m->a[credited + 1u] + 2u);
        ctx_set_total(m, up, ctx_total(m, up) + 2u);
      }
    }
  }

  if (m->deficit == 0 && (!PPMD_I || link != 0)) {
    next = pm_build(m, e, c, 0, credited);
    if (next == 0) {
#if PPMD_I
      ent_set_link(m, e, 0);
#endif
      pm_no_room(m, m->longest);
      return;
    }
    ent_set_link(m, e, next);
    m->cur = m->longest = next;
    return;
  }

  m->a[m->text++] = sym;
  if (m->text >= m->units) {
    pm_no_room(m, m->longest);
    return;
  }
  added = m->text;
#if PPMD_I
  if (link == 0) {
    next = pm_reduce(m, credited);
  }
  else if (link < m->units) {
    next = pm_build(m, e, c, 1, credited);
  }
  else {
    next = link;
  }
  if (next == 0) {
    pm_no_room(m, m->longest);
    return;
  }
  m->deficit--;
#else
  if (link == 0) {
    ent_set_link(m, e, added);
    next = c;
  }
  else {
    next = link;
    if (link <= m->text) {
      next = pm_build(m, e, c, 1, credited);
      if (next == 0) {
        pm_no_room(m, m->longest);
        return;
      }
    }
    m->deficit--;
  }
#endif
  if (m->deficit == 0) {
    added = next;
    if (m->longest != c) {
      m->text--;
    }
  }

  if (m->longest != c) {
    const uint32_t nc = ctx_count(m, c);
    const uint32_t rest = ctx_total(m, c) - nc - freq + 1u;
    for (k = m->longest; k != c; k = ctx_shorter(m, k)) {
      const unsigned n = ctx_count(m, k);
      uint32_t list, s, cf, sf;
      unsigned f;
      if (n != 1u) {
        list = ctx_list(m, k);
        if ((n & 1u) == 0) {
          const unsigned units = n / 2u;
          const unsigned from = m->units_class[units];
          const unsigned to = m->units_class[units + 1u];
          if (from != to) {
            const uint32_t p = al_list(m, to);
            if (p == 0) {
              pm_no_room(m, k);
              return;
            }
            memcpy(m->a + p, m->a + list, (size_t)units * PM_UNIT);
            al_push(m, from, list);
            list = p;
            ctx_set_list(m, k, list);
          }
        }
        s = ctx_total(m, k);
#if PPMD_I
        s += 3u * n <= nc;
#else
        s += (2u * n < nc) + 2u * ((4u * n <= nc) & (s <= 8u * n));
#endif
      }
      else {
        list = al_list(m, 0);
        if (list == 0) {
          pm_no_room(m, k);
          return;
        }
        ent_copy(m, list, ctx_single(k));
        ctx_set_list(m, k, list);
        f = m->a[list + 1u];
        f = f < 30u ? 2u * f : 120u;
        m->a[list + 1u] = (uint8_t)f;
        s = f + m->init_esc + (nc > 3u);
      }
      cf = 2u * freq * (s + 6u);
      sf = rest + s;
      if (cf < 6u * sf) {
        f = 1u + (cf > sf) + (cf >= 4u * sf);
        s += PPMD_I ? 4u : 3u;
      }
      else {
#if PPMD_I
        f = 4u + (cf > 9u * sf) + (cf > 12u * sf) + (cf > 15u * sf);
#else
        f = 4u + (cf >= 9u * sf) + (cf >= 12u * sf) + (cf >= 15u * sf);
#endif
        s += f;
      }
      list += n * PM_ENTRY;
      m->a[list] = sym;
      m->a[list + 1u] = (uint8_t)f;
      ent_set_link(m, list, added);
      ctx_set_total(m, k, s);
      ctx_set_count(m, k, n + 1u);
#if PPMD_I
      if (PM_HIGH(sym)) {
        m->a[k + 1u] |= PM_FLAG_HIGH;
      }
#endif
    }
  }
  m->cur = m->longest = next;
}

/** On to the next symbol's context after one coded with no escape. */
static inline void pm_next(pm_t * m) {
  if (m->deficit == 0) {
    const uint32_t link = ent_link(m, m->last);
#if PPMD_I
    if (link >= m->units) {
#else
    if (link > m->text) {
#endif
      m->cur = m->longest = link;
      return;
    }
  }
  pm_update(m);
}

/* ---- the state a symbol is coded with --------------------------------------------------- */

/** The probability of a one-symbol context's symbol. */
static inline uint16_t * pm_bin(pm_t * m, uint32_t c) {
  static const uint8_t neighbour[256] = {0, 2, 4, 4, 4, 4, 4, 4, 4, 4, 4};
  const uint32_t e = ctx_single(c);
  const unsigned ns = ctx_count(m, ctx_shorter(m, c));
  unsigned col = m->success + (ns >= 12u ? 6u : neighbour[ns - 1u]);
  col += ((uint32_t)m->run >> 26) & 0x20u;
#if PPMD_I
  col += m->a[c + 1u];
  return &m->bin[m->quant[m->a[e + 1u] - 1u]][col & 63u];
#else
  m->high_flag = PM_HIGH(m->a[m->last]) ? 8u : 0u;
  col += m->high_flag + (PM_HIGH(m->a[e]) ? 16u : 0u);
  return &m->bin[(m->a[e + 1u] - 1u) & 127u][col];
#endif
}

/** A one-symbol context held the symbol. */
static inline void pm_bin_hit(pm_t * m, uint32_t c, uint16_t * p) {
  const uint32_t e = ctx_single(c);
  *p = (uint16_t)(*p + 128u - ((*p + 32u) >> 7));
  m->last = e;
  m->success = 1;
  m->run++;
  if (m->a[e + 1u] < PM_SINGLE_MAX) {
    m->a[e + 1u]++;
  }
}

/** It did not. */
static inline void pm_bin_miss(pm_t * m, uint32_t c, uint16_t * p) {
  static const uint8_t esc[16] = {
      25, 14, 9, 7, 5, 5, 4, 4, 4, 3, 3, 3, 2, 2, 2, 2};
  *p = (uint16_t)(*p - ((*p + 32u) >> 7));
  m->init_esc = esc[*p >> 10];
  m->mask[m->a[ctx_single(c)]] = m->mask_id;
  m->success = 0;
}

/** Entry `e` of a context with nothing masked was coded. */
static inline void pm_hit(pm_t * m, uint32_t c, uint32_t list, uint32_t e) {
  const uint32_t total = ctx_total(m, c);
  unsigned f = m->a[e + 1u];
  if (e == list) {
    m->success = PPMD_I ? 2u * f >= total : 2u * f > total;
    m->run += (int32_t)m->success;
  }
  else {
    m->success = 0;
  }
  f += 4u;
  m->a[e + 1u] = (uint8_t)f;
  ctx_set_total(m, c, total + 4u);
  if (e != list && f > m->a[e - PM_ENTRY + 1u]) {
    ent_swap(m, e, e - PM_ENTRY);
    e -= PM_ENTRY;
  }
  m->last = e;
  if (f > PM_MAX_FREQ) {
    pm_rescale(m);
  }
}

/** Mask every symbol of a context. */
static inline void pm_mask_all(pm_t * m, uint32_t list, unsigned n) {
  unsigned i;
  for (i = 0; i < n; i++) {
    m->mask[m->a[list + i * PM_ENTRY]] = m->mask_id;
  }
}

/** A context with nothing masked did not hold the symbol. */
static inline void pm_miss(pm_t * m, uint32_t list, unsigned n) {
  m->success = 0;
#if !PPMD_I
  m->high_flag = PM_HIGH(m->a[m->last]) ? 8u : 0u;
#endif
  pm_mask_all(m, list, n);
}

/** After an escape: on to the next shorter context with more symbols. 0 when
 * the root was escaped from, which is the end mark. */
static inline int pm_shorter(pm_t * m) {
  const unsigned n = ctx_count(m, m->cur);
  uint32_t c = m->cur;
  do {
    c = ctx_shorter(m, c);
    if (c == 0) {
      return 0;
    }
    m->deficit++;
  } while (ctx_count(m, c) == n);
  m->cur = c;
  return 1;
}

/** The estimator for the current context, n0 being the count of the one
 * escaped from, and the escape frequency it gives. */
static inline pm_see_t * pm_see(pm_t * m, unsigned n0, uint32_t * esc) {
  const uint32_t c = m->cur;
  const unsigned n = ctx_count(m, c);
  pm_see_t * s;
  unsigned e;
  if (n == 256u) {
    *esc = 1;
    return &m->see_dummy;
  }
  {
    const unsigned ns = ctx_count(m, ctx_shorter(m, c));
#if PPMD_I
    s = &m->see[m->quant[n + 1u] - 3u][(ctx_total(m, c) > 11u * n) +
        2u * (2u * n < ns + n0) + (m->a[c + 1u] & 0x1Cu)];
#else
    s = &m->see[m->quant[n - n0 - 1u]][(n - n0 < ns - n) +
        2u * (ctx_total(m, c) < 11u * n) + 4u * (n0 > n - n0) + m->high_flag];
#endif
  }
  e = s->sum >> s->shift;
  s->sum = (uint16_t)(s->sum - e);
  *esc = e != 0 ? e : 1u;
  return s;
}

/** Entry `e` of the current context was coded, others being masked. */
static inline void pm_masked_hit(pm_t * m, pm_see_t * s, uint32_t e) {
  const unsigned f = m->a[e + 1u] + 4u;
  if (s->shift < 7u && --s->countdown == 0) {
    s->sum = (uint16_t)(s->sum << 1);
    s->countdown = (uint8_t)(3u << s->shift);
    s->shift++;
  }
  m->last = e;
  m->run = m->run0;
  m->a[e + 1u] = (uint8_t)f;
  ctx_set_total(m, m->cur, ctx_total(m, m->cur) + 4u);
  if (f > PM_MAX_FREQ) {
    pm_rescale(m);
  }
}

/** Forget the masked symbols. */
static inline void pm_unmask(pm_t * m) {
  if (++m->mask_id == 0) {
    memset(m->mask, 0, sizeof(m->mask));
    m->mask_id = 1;
  }
}
