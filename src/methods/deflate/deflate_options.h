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
 * @file deflate_options.h
 *
 * The options a deflate encoder or decoder takes, as schema entries.
 *
 * deflate declares them, and so do gzip and zlib, which hand them on to the
 * deflate inside: a wrapper can refuse a misspelled name only if it declares
 * the ones it hands on. They are written once so that the three cannot come to
 * differ.
 *
 * The other `limits.*` are not here, because each method states its own
 * defaults.
 */

#ifndef GHOTI_IO_GCOMP_SRC_DEFLATE_OPTIONS_H
#define GHOTI_IO_GCOMP_SRC_DEFLATE_OPTIONS_H

#include <ghoti.io/compress/macros.h>
#include <ghoti.io/compress/method.h>

#define DEFLATE_LEVEL_DEFAULT 6
#define DEFLATE_LEVEL_MIN 0
#define DEFLATE_LEVEL_MAX 9
#define DEFLATE_WINDOW_BITS_DEFAULT 15
#define DEFLATE_WINDOW_BITS_MIN 8
#define DEFLATE_WINDOW_BITS_MAX 15
#define DEFLATE_STRATEGY_DEFAULT "default"

/**
 * @brief The strategies deflate_encode.c knows.
 *
 * It already refuses a name it does not know rather than falling back to the
 * default silently. Declaring them moves that refusal to where the caller set
 * the value, and lets introspection report the set.
 */
#define DEFLATE_STRATEGY_VALUES                                                \
  (const char * const[]) {                                                     \
    "default", "lazy", "huffman_only", "rle", "fixed", NULL                    \
  }

/**
 * @brief The entries, in the order of gcomp_option_schema_t.
 *
 * `deflate.dictionary` is RFC 1950 section 2.2's preset dictionary, which is
 * history rather than anything RFC 1951 defines: the bytes go into the window
 * and the hash chains ahead of the first block, and the first distances reach
 * back into them. A raw deflate stream has no way to say it needs one, so this
 * is the caller saying so; under the zlib wrapper FDICT and DICTID carry that
 * instead.
 */
#define DEFLATE_OPTION_SCHEMAS                                                 \
  {                                                                            \
      "deflate.level",                                                         \
      GCOMP_OPT_INT64,                                                         \
      1,                                                                       \
      {.i64 = DEFLATE_LEVEL_DEFAULT},                                          \
      1,                                                                       \
      1,                                                                       \
      DEFLATE_LEVEL_MIN,                                                       \
      DEFLATE_LEVEL_MAX,                                                       \
      0,                                                                       \
      0,                                                                       \
      "Compression level 0 (none) to 9 (best)",                                \
      NULL,                                                                    \
  },                                                                           \
  {                                                                            \
      "deflate.window_bits",                                                   \
      GCOMP_OPT_UINT64,                                                        \
      1,                                                                       \
      {.ui64 = DEFLATE_WINDOW_BITS_DEFAULT},                                   \
      1,                                                                       \
      1,                                                                       \
      0,                                                                       \
      0,                                                                       \
      DEFLATE_WINDOW_BITS_MIN,                                                 \
      DEFLATE_WINDOW_BITS_MAX,                                                 \
      "LZ77 window size in bits (8..15, 32KiB max)",                           \
      NULL,                                                                    \
  },                                                                           \
  {                                                                            \
      "deflate.dictionary",                                                    \
      GCOMP_OPT_BYTES,                                                         \
      0,                                                                       \
      {.ui64 = 0},                                                             \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      "Preset dictionary: history the stream starts from (RFC 1950 2.2)",      \
      NULL,                                                                    \
  },                                                                           \
  {                                                                            \
      "deflate.strategy",                                                      \
      GCOMP_OPT_STRING,                                                        \
      1,                                                                       \
      {.str = DEFLATE_STRATEGY_DEFAULT},                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      "Strategy: default, lazy, huffman_only, rle, fixed",                     \
      DEFLATE_STRATEGY_VALUES,                                                 \
  },                                                                           \
  {                                                                            \
      "limits.max_window_bytes",                                               \
      GCOMP_OPT_UINT64,                                                        \
      0,                                                                       \
      {.ui64 = 0},                                                             \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      0,                                                                       \
      "Maximum decoder window bytes",                                          \
      NULL,                                                                    \
  }

/** @brief Their names, in the same order. */
#define DEFLATE_OPTION_KEYS                                                    \
  "deflate.level", "deflate.window_bits", "deflate.dictionary",                \
      "deflate.strategy", "limits.max_window_bytes"

#endif // GHOTI_IO_GCOMP_SRC_DEFLATE_OPTIONS_H
