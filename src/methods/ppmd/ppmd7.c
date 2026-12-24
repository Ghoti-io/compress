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
 * @file ppmd7.c
 *
 * PPMd variant H as 7z uses it (coder 03 04 01), with LZMA's range coder: the
 * method "ppmd7". The model and the coder are in the two included bodies.
 */

#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/macros.h>

#include "../../autoreg/autoreg_platform.h"
#include <ghoti.io/compress/ppmd.h>

#define PPMD_I 0
#define PPMD_NAME "ppmd7"
#define PPMD_ORDER_MAX 64u
#define PPMD_ORDER_DEFAULT 6u
#define PPMD_MEMORY_MIN (1u << 11)
#define PPMD_MEMORY_MAX (0xFFFFFFFFu - 36u)
#define PPMD_MEMORY_DEFAULT (16u << 20)

#include "ppmd_model_body.h"

#include "ppmd_codec_body.h"

static const gcomp_option_schema_t g_ppmd_option_schemas[] = {
    {PPMD_NAME ".order", GCOMP_OPT_UINT64, 1, {.ui64 = PPMD_ORDER_DEFAULT}, 1, 1,
        0, 0, 2, PPMD_ORDER_MAX,
        "How many bytes of context a symbol is predicted from, 2 to 64.", NULL},
    {PPMD_NAME ".memory_size", GCOMP_OPT_UINT64, 1,
        {.ui64 = PPMD_MEMORY_DEFAULT}, 1, 1, 0, 0, PPMD_MEMORY_MIN,
        PPMD_MEMORY_MAX,
        "The model's memory in bytes. Part of the format: a decoder needs the "
        "encoder's number.",
        NULL},
    {PPMD_NAME ".uncompressed_size", GCOMP_OPT_UINT64, 1, {.ui64 = UINT64_MAX},
        0, 0, 0, 0, 0, 0,
        "Where the decoder stops, as a container that writes no end mark (7z) "
        "records it; the default stops at the end mark.",
        NULL},
    {PPMD_NAME ".end_mark", GCOMP_OPT_BOOL, 1, {.b = 1}, 0, 0, 0, 0, 0, 0,
        "Whether the encoder writes an end mark. 7z does not allow one.", NULL},
    {"limits.max_output_bytes", GCOMP_OPT_UINT64, 1,
        {.ui64 = GCOMP_DEFAULT_MAX_OUTPUT_BYTES}, 0, 0, 0, 0, 0, 0,
        "Maximum decompressed output", NULL},
    {"limits.max_memory_bytes", GCOMP_OPT_UINT64, 1, {.ui64 = 0}, 0, 0, 0, 0, 0,
        0, "Most memory a decoder's model may take", NULL},
    {"limits.max_expansion_ratio", GCOMP_OPT_UINT64, 1,
        {.ui64 = GCOMP_PPMD_MAX_EXPANSION_RATIO}, 0, 0, 0, 0, 0, 0,
        "Maximum output/input ratio; default is this format's own ceiling",
        NULL},
};

/* Kept in step with the schema above by SchemaAllMethodsTest. */
static const char * const g_ppmd_option_keys[] = {PPMD_NAME ".order",
    PPMD_NAME ".memory_size", PPMD_NAME ".uncompressed_size",
    PPMD_NAME ".end_mark",
    "limits.max_output_bytes", "limits.max_memory_bytes",
    "limits.max_expansion_ratio"};

static const gcomp_method_schema_t g_ppmd_schema = {g_ppmd_option_schemas,
    sizeof(g_ppmd_option_schemas) / sizeof(g_ppmd_option_schemas[0]),
    GCOMP_UNKNOWN_KEY_ERROR, g_ppmd_option_keys};

static const gcomp_method_schema_t * ppmd_get_schema(void) {
  return &g_ppmd_schema;
}

/* No encode_bound: a byte can cost an escape in every context there is, and the
 * bound that follows from it is so far above what any input does that a buffer
 * of that size would be a trap rather than a help. */
static const gcomp_method_t g_ppmd_method = {
    .abi_version = GCOMP_METHOD_ABI_VERSION,
    .size = sizeof(gcomp_method_t),
    .name = PPMD_NAME,
    .capabilities = GCOMP_CAP_ENCODE | GCOMP_CAP_DECODE,
    .create_encoder = ppmd_create_encoder,
    .create_decoder = ppmd_create_decoder,
    .destroy_encoder = pe_destroy,
    .destroy_decoder = pd_destroy,
    .get_schema = ppmd_get_schema,
};

gcomp_status_t gcomp_method_ppmd7_register(gcomp_registry_t * registry) {
  if (!registry) {
    return GCOMP_ERR_INVALID_ARG;
  }
  return gcomp_registry_register(registry, &g_ppmd_method);
}

GCOMP_AUTOREG_METHOD(ppmd7, gcomp_method_ppmd7_register)
