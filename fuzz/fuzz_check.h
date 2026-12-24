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
 * @file fuzz_check.h
 *
 * What the harnesses hold the library to, beyond not crashing.
 */

#ifndef GHOTIIO_COMPRESS_FUZZ_CHECK_H
#define GHOTIIO_COMPRESS_FUZZ_CHECK_H

#include <stdio.h>
#include <stdlib.h>

#include "ghoti.io/compress/errors.h"

/**
 * @brief Abort if a codec could not be created because the harness asked
 *        wrongly.
 *
 * A harness that returns quietly here exercises nothing, and looks the same as
 * one that found nothing.
 */
static inline void fuzz_check_created(gcomp_status_t status) {
  if (status == GCOMP_ERR_INVALID_ARG || status == GCOMP_ERR_UNSUPPORTED) {
    fprintf(stderr, "create failed: %s\n", gcomp_status_to_string(status));
    abort();
  }
}

/**
 * @brief Abort if a decoder blamed the caller, or itself, for its input.
 *
 * The harness passes valid arguments, so whatever is wrong is in the data.
 * Only the first failure of a stream is judged: what a decoder says once it
 * has failed is another matter.
 *
 * @param status What the call returned.
 * @param failed Set once a call has failed; start it at zero.
 */
static inline void fuzz_check_data_status(gcomp_status_t status, int * failed) {
  if (*failed || status == GCOMP_OK) {
    return;
  }
  *failed = 1;
  if (status == GCOMP_ERR_INVALID_ARG || status == GCOMP_ERR_INTERNAL) {
    fprintf(stderr, "bad data gave %s\n", gcomp_status_to_string(status));
    abort();
  }
}

/// The same for a call that decodes a whole stream at once.
static inline void fuzz_check_buffer_status(gcomp_status_t status) {
  int failed = 0;
  fuzz_check_data_status(status, &failed);
}

#endif // GHOTIIO_COMPRESS_FUZZ_CHECK_H
