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
 * @file test_zstd_error_codes.cpp
 *
 * Bad data is GCOMP_ERR_CORRUPT.  Inside the block decoder the same
 * conditions once came out as GCOMP_ERR_INVALID_ARG, which tells a caller the
 * mistake was theirs, and as GCOMP_ERR_LIMIT, which tells them to raise a
 * limit there is none to raise.
 */

#include <cstdint>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
#include <gtest/gtest.h>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

/// A frame holding one compressed block, with a 128 KiB window.
Bytes frame(const Bytes & block) {
  Bytes s = {0x28, 0xB5, 0x2F, 0xFD, 0x00, 0x38};
  const uint32_t header =
      1u | (2u << 1) | (static_cast<uint32_t>(block.size()) << 3);
  for (int i = 0; i < 3; i++) {
    s.push_back(static_cast<uint8_t>(header >> (8 * i)));
  }
  s.insert(s.end(), block.begin(), block.end());
  return s;
}

/// A literals section repeating one byte @p size times.
Bytes rleLiterals(uint32_t size) {
  return {static_cast<uint8_t>(0x0D | ((size & 15u) << 4)),
      static_cast<uint8_t>(size >> 4), static_cast<uint8_t>(size >> 12), 'a'};
}

Bytes join(Bytes a, const Bytes & b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

gcomp_status_t decode(const Bytes & in) {
  gcomp_decoder_t * decoder = nullptr;
  EXPECT_EQ(
      gcomp_decoder_create(gcomp_registry_default(), "zstd", nullptr, &decoder),
      GCOMP_OK);
  Bytes out(size_t{1} << 19);
  gcomp_buffer_t input = {in.data(), in.size(), 0};
  gcomp_buffer_t output = {out.data(), out.size(), 0};
  gcomp_status_t status = gcomp_decoder_update(decoder, &input, &output);
  if (status == GCOMP_OK) {
    status = gcomp_decoder_finish(decoder, &output);
  }
  gcomp_decoder_destroy(decoder);
  return status;
}

// One sequence, each of its three codes repeated, and a bit stream that holds
// nothing: four literals, then three bytes from one back.
const Bytes kShortMatch = {0x01, 0x54, 0x04, 0x00, 0x00, 0x01};

TEST(ZstdErrorCodes, ABlockThatEndsAfterItsLiterals) {
  EXPECT_EQ(decode(frame({0x00})), GCOMP_ERR_CORRUPT);
}

TEST(ZstdErrorCodes, SequencesWithNoBitStream) {
  EXPECT_EQ(decode(frame({0x00, 0x01, 0x00})), GCOMP_ERR_CORRUPT);
}

TEST(ZstdErrorCodes, MoreLiteralsThanABlockHolds) {
  EXPECT_EQ(
      decode(frame(join(rleLiterals(131073), {0x00}))), GCOMP_ERR_CORRUPT);
  EXPECT_EQ(decode(frame(join(rleLiterals(131072), {0x00}))), GCOMP_OK);
}

TEST(ZstdErrorCodes, SequencesThatMakeMoreThanABlockHolds) {
  // The literals fill the block by themselves, so the match is too much.
  EXPECT_EQ(
      decode(frame(join(rleLiterals(131072), kShortMatch))), GCOMP_ERR_CORRUPT);
  EXPECT_EQ(decode(frame(join(rleLiterals(131069), kShortMatch))), GCOMP_OK);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
