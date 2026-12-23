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
 * @file lzw_profile.h
 *
 * LZW profile interface: CLEAR/END semantics, initial/max code width,
 * code-width growth, bit-packing order (LSB vs MSB). Two reference
 * profiles: GIF (LSB, no early change) and TIFF (MSB, early change). The
 * early change can also be chosen on its own; see lzw_profile.c.
 */

#ifndef GHOTI_IO_GCOMP_SRC_METHODS_LZW_LZW_PROFILE_H
#define GHOTI_IO_GCOMP_SRC_METHODS_LZW_LZW_PROFILE_H

#include <ghoti.io/compress/macros.h>

#include "lzw_bitio.h"
#include <stdint.h>


#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  LZW_PROFILE_GIF,
  LZW_PROFILE_TIFF,
  LZW_PROFILE_UNKNOWN,
} lzw_profile_id_t;

/**
 * @brief Resolve profile from format string ("gif" or "tiff").
 */
GCOMP_INTERNAL_API lzw_profile_id_t lzw_profile_from_string(const char * format);

/**
 * @brief CLEAR code (e.g. 256).
 */
GCOMP_INTERNAL_API uint32_t lzw_profile_clear_code(lzw_profile_id_t profile, unsigned lit_width);

/**
 * @brief EOI (end-of-information) code (e.g. 257).
 */
GCOMP_INTERNAL_API uint32_t lzw_profile_eoi_code(lzw_profile_id_t profile, unsigned lit_width);

/**
 * @brief Initial code width in bits for data codes (GIF: 9 after CLEAR/EOI;
 * TIFF: 9).
 */
unsigned lzw_profile_initial_code_bits(
    lzw_profile_id_t profile, unsigned lit_width);

/**
 * @brief Bit order for stream (GIF = LSB, TIFF = MSB).
 */
GCOMP_INTERNAL_API lzw_bitio_order_t lzw_profile_bit_order(lzw_profile_id_t profile);

/**
 * @brief Whether the profile widens its codes one entry early when the caller
 *        does not say (GIF = 0, TIFF = 1).
 */
GCOMP_INTERNAL_API int lzw_profile_early_change(lzw_profile_id_t profile);

/**
 * @brief Whether to increment code width after adding this next_code.
 *
 * With early change: when next_code == 2^current_bits - 1.
 * Without: when next_code == 2^current_bits.
 */
GCOMP_INTERNAL_API int lzw_profile_should_increment_bits(
    int early_change, uint32_t next_code, unsigned current_bits);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCOMP_SRC_METHODS_LZW_LZW_PROFILE_H
