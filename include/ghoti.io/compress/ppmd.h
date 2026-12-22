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
 * @file ppmd.h
 *
 * PPMd methods for the Ghoti.io Compress library.
 *
 * PPMd predicts each byte from the few before it and codes how surprising it
 * was. On text it beats everything else here; it is as slow to decode as to
 * encode, and a decoder needs the encoder's memory. Two variants are in use,
 * and a stream of one is noise to the other:
 *
 * - `"ppmd7"`: variant H with LZMA's range coder, as 7z uses it (coder
 *   03 04 01). Order 2 to 64.
 * - `"ppmd8"`: variant I revision 1 with a carryless range coder, as ZIP
 *   method 98 uses it. Order 2 to 16.
 *
 * Both are raw streams: the order and the memory size are not in them, so a
 * container records those and they are options here (`ppmd7.order`,
 * `ppmd7.memory_size` and the same for ppmd8). See
 * documentation/modules/ppmd.md.
 */

#ifndef GHOTI_IO_GCOMP_PPMD_H
#define GHOTI_IO_GCOMP_PPMD_H

#include <ghoti.io/compress/macros.h>

#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/registry.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The most a PPMd stream can expand, output over input.
 *
 * The surest prediction either variant makes is 16352 in 16384, which costs
 * 0.00282 bits: 2837 bytes from one.
 */
#define GCOMP_PPMD_MAX_EXPANSION_RATIO 2900ULL

/**
 * @brief Register the ppmd7 method (variant H, 7z's) with a registry.
 *
 * @param registry The registry to register with (must not be NULL)
 * @return ::GCOMP_OK on success, ::GCOMP_ERR_INVALID_ARG if registry is NULL
 */
GCOMP_API gcomp_status_t gcomp_method_ppmd7_register(
    gcomp_registry_t * registry);

/**
 * @brief Register the ppmd8 method (variant I, ZIP method 98's) with a registry.
 *
 * @param registry The registry to register with (must not be NULL)
 * @return ::GCOMP_OK on success, ::GCOMP_ERR_INVALID_ARG if registry is NULL
 */
GCOMP_API gcomp_status_t gcomp_method_ppmd8_register(
    gcomp_registry_t * registry);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCOMP_PPMD_H
