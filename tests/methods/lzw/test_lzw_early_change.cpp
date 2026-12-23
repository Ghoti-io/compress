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
 * @file test_lzw_early_change.cpp
 *
 * `lzw.early_change`: where the code width steps up, chosen apart from the bit
 * order.  PDF's LZWDecode filter needs it (ISO 32000-1, 7.4.4.3, Table 8).
 */

#include "lzw_early_change_vectors.h"
#include <algorithm>
#include <cstdint>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

Bytes patternInput(size_t n) {
  Bytes out(n);
  for (size_t i = 0; i < n; i++) {
    out[i] = (uint8_t)(i * 7 + i / 13);
  }
  return out;
}

Bytes randomInput(size_t n) {
  Bytes out(n);
  uint32_t x = 17;
  for (size_t i = 0; i < n; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    out[i] = (uint8_t)(x >> 24);
  }
  return out;
}

/// @param early 0 or 1 to set the option, -1 to leave it unset.
gcomp_options_t * makeOptions(const char * format, int early) {
  gcomp_options_t * o = nullptr;
  EXPECT_EQ(gcomp_options_create(&o), GCOMP_OK);
  EXPECT_EQ(gcomp_options_set_string(o, "lzw.format", format), GCOMP_OK);
  if (early >= 0) {
    EXPECT_EQ(gcomp_options_set_bool(o, "lzw.early_change", early), GCOMP_OK);
  }
  return o;
}

gcomp_status_t decode(
    const Bytes & in, const char * format, int early, Bytes * out) {
  gcomp_options_t * o = makeOptions(format, early);
  out->assign(65536, 0);
  size_t used = 0;
  const gcomp_status_t s =
      gcomp_decode_buffer(gcomp_registry_default(), "lzw", o, in.data(),
          in.size(), out->data(), out->size(), &used);
  gcomp_options_destroy(o);
  out->resize(used);
  return s;
}

Bytes encode(const Bytes & in, const char * format, int early) {
  gcomp_options_t * o = makeOptions(format, early);
  Bytes out(in.size() * 2 + 64);
  size_t used = 0;
  EXPECT_EQ(gcomp_encode_buffer(gcomp_registry_default(), "lzw", o, in.data(),
                in.size(), out.data(), out.size(), &used),
      GCOMP_OK);
  gcomp_options_destroy(o);
  out.resize(used);
  return out;
}

const Bytes kGsLate(std::begin(kGhostscriptLate), std::end(kGhostscriptLate));
const Bytes kGsEarly(
    std::begin(kGhostscriptEarly), std::end(kGhostscriptEarly));
const Bytes kGo(std::begin(kGoLate), std::end(kGoLate));

TEST(LzwEarlyChange, StreamsFromTwoOtherEncodersDecode) {
  Bytes out;
  EXPECT_EQ(decode(kGsLate, "tiff", 0, &out), GCOMP_OK);
  EXPECT_EQ(out, patternInput(5000));
  EXPECT_EQ(decode(kGo, "tiff", 0, &out), GCOMP_OK);
  EXPECT_EQ(out, randomInput(4500));
  EXPECT_EQ(decode(kGsEarly, "tiff", 1, &out), GCOMP_OK);
  EXPECT_EQ(out, patternInput(5000));
}

TEST(LzwEarlyChange, AStreamReadTheWrongWayDoesNotDecode) {
  Bytes out;
  EXPECT_NE(decode(kGsEarly, "tiff", 0, &out), GCOMP_OK);
  EXPECT_NE(out, patternInput(5000));
  EXPECT_NE(decode(kGsLate, "tiff", 1, &out), GCOMP_OK);
  EXPECT_NE(out, patternInput(5000));
  EXPECT_NE(decode(kGo, "tiff", 1, &out), GCOMP_OK);
  EXPECT_NE(out, randomInput(4500));
}

TEST(LzwEarlyChange, OurStreamsAreTheirs) {
  EXPECT_EQ(encode(patternInput(5000), "tiff", 0), kGsLate);
  EXPECT_EQ(encode(patternInput(5000), "tiff", 1), kGsEarly);
}

TEST(LzwEarlyChange, UnsetTakesTheFormatsOwnRule) {
  const Bytes in = patternInput(5000);
  EXPECT_EQ(encode(in, "tiff", -1), encode(in, "tiff", 1));
  EXPECT_NE(encode(in, "tiff", -1), encode(in, "tiff", 0));
  EXPECT_EQ(encode(in, "gif", -1), encode(in, "gif", 0));
  EXPECT_NE(encode(in, "gif", -1), encode(in, "gif", 1));

  Bytes out;
  EXPECT_EQ(decode(kGsEarly, "tiff", -1, &out), GCOMP_OK);
  EXPECT_EQ(out, in);
}

// Every length, because the width of the last code is wrong only at lengths
// where the final entry lands on a step; see
// LzwRoundtripTest.TiffFinalCodeWidthMatchesTheDecoderAtEveryBoundary.
TEST(LzwEarlyChange, EveryLengthRoundTripsUnderEitherRule) {
  for (size_t n = 0; n < 3000; n++) {
    const Bytes in = patternInput(n);
    for (const char * format : {"gif", "tiff"}) {
      for (int early : {0, 1}) {
        Bytes out;
        ASSERT_EQ(decode(encode(in, format, early), format, early, &out),
            GCOMP_OK)
            << format << " early=" << early << " n=" << n;
        ASSERT_EQ(out, in) << format << " early=" << early << " n=" << n;
      }
    }
  }
}

// The rule belongs to the options, so it has to survive a reset.
TEST(LzwEarlyChange, ResetKeepsTheRule) {
  gcomp_options_t * o = makeOptions("tiff", 0);
  gcomp_decoder_t * dec = nullptr;
  ASSERT_EQ(gcomp_decoder_create(gcomp_registry_default(), "lzw", o, &dec),
      GCOMP_OK);
  for (int pass = 0; pass < 2; pass++) {
    Bytes out(5000);
    gcomp_buffer_t in_buf = {kGsLate.data(), kGsLate.size(), 0};
    gcomp_buffer_t out_buf = {out.data(), out.size(), 0};
    EXPECT_EQ(gcomp_decoder_update(dec, &in_buf, &out_buf), GCOMP_OK);
    EXPECT_EQ(gcomp_decoder_finish(dec, &out_buf), GCOMP_OK);
    EXPECT_EQ(out_buf.used, 5000u) << "pass " << pass;
    EXPECT_EQ(out, patternInput(5000)) << "pass " << pass;
    ASSERT_EQ(gcomp_decoder_reset(dec), GCOMP_OK);
  }
  gcomp_decoder_destroy(dec);
  gcomp_options_destroy(o);
}

// PDF writers leave the end code off, and readers accept it.  finish() says so
// and the data is all there, whichever way it is read.
TEST(LzwEarlyChange, AStreamWithNoEndCodeStillGivesItsBytes) {
  const Bytes want = patternInput(5000);
  for (int early : {0, 1}) {
    // The end code is 11 bits wide here, so it spans the last two bytes or
    // three; what stays of the last data code must be whole.
    Bytes cut = early ? kGsEarly : kGsLate;
    Bytes out;
    size_t dropped = 0;
    do {
      cut.pop_back();
      dropped++;
      ASSERT_LE(dropped, 2u) << "early=" << early;
    } while (decode(cut, "tiff", early, &out) == GCOMP_OK);
    EXPECT_EQ(decode(cut, "tiff", early, &out), GCOMP_ERR_CORRUPT);
    EXPECT_EQ(out, want) << "early=" << early;

    // A few bytes at a time, into windows smaller than a decoded string.
    gcomp_options_t * o = makeOptions("tiff", early);
    gcomp_decoder_t * dec = nullptr;
    ASSERT_EQ(gcomp_decoder_create(gcomp_registry_default(), "lzw", o, &dec),
        GCOMP_OK);
    Bytes got;
    size_t at = 0;
    for (;;) {
      uint8_t window[3];
      gcomp_buffer_t in_buf = {
          cut.data() + at, std::min<size_t>(5, cut.size() - at), 0};
      gcomp_buffer_t out_buf = {window, sizeof window, 0};
      ASSERT_EQ(gcomp_decoder_update(dec, &in_buf, &out_buf), GCOMP_OK);
      at += in_buf.used;
      got.insert(got.end(), window, window + out_buf.used);
      if (in_buf.used == 0 && out_buf.used == 0) {
        break;
      }
    }
    // What is left is the start of the end code.
    EXPECT_LE(cut.size() - at, 2u);
    EXPECT_EQ(got, want) << "early=" << early;
    gcomp_buffer_t none = {nullptr, 0, 0};
    EXPECT_EQ(gcomp_decoder_finish(dec, &none), GCOMP_ERR_CORRUPT);
    gcomp_decoder_destroy(dec);
    gcomp_options_destroy(o);
  }
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
