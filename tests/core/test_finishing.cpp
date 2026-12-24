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
 * @file test_finishing.cpp
 *
 * Once finish() has been called, every registered encoder refuses new input
 * and flushes, whether the end of the stream is still draining or is all out,
 * and the refusal leaves the stream as it was.
 */

#include <algorithm>
#include <cstdint>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
#include <gtest/gtest.h>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include "core/registry_internal.h"
}

namespace {

std::vector<std::string> method_names() {
  const char * names[64];
  const size_t n =
      gcomp_registry_names(gcomp_registry_default(), names, 64);
  EXPECT_LE(n, 64u);
  std::vector<std::string> out(names, names + std::min(n, (size_t)64));
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<uint8_t> sample(size_t n) {
  std::vector<uint8_t> d(n);
  uint32_t x = 7;
  for (size_t i = 0; i < n; i++) {
    x = x * 1103515245u + 12345u;
    d[i] = (uint8_t)('a' + ((x >> 24) % 23));
  }
  return d;
}

// Run finish() with the given room until it says it is done.
void finish_rest(gcomp_encoder_t * e, std::vector<uint8_t> & out,
    size_t & used) {
  for (int i = 0; i < 100000; i++) {
    gcomp_buffer_t ob = {out.data(), out.size(), used};
    const gcomp_status_t s = gcomp_encoder_finish(e, &ob);
    used = ob.used;
    if (s != GCOMP_ERR_LIMIT) {
      ASSERT_EQ(s, GCOMP_OK) << gcomp_encoder_get_error_detail(e);
      return;
    }
    ASSERT_LT(used, out.size());
  }
  FAIL() << "finish() never completed";
}

// Offer more input and a flush, and require that neither is taken.
void expect_refused(gcomp_encoder_t * e, const char * when) {
  SCOPED_TRACE(when);
  const std::vector<uint8_t> more = sample(5000);
  std::vector<uint8_t> room(1u << 16);
  gcomp_buffer_t in = {(void *)more.data(), more.size(), 0};
  gcomp_buffer_t ob = {room.data(), room.size(), 0};
  EXPECT_EQ(gcomp_encoder_update(e, &in, &ob), GCOMP_ERR_INVALID_ARG);
  EXPECT_EQ(in.used, 0u);
  EXPECT_EQ(ob.used, 0u);
  for (gcomp_flush_t mode : {GCOMP_FLUSH_SYNC, GCOMP_FLUSH_FULL}) {
    const gcomp_status_t s = gcomp_encoder_flush(e, &ob, mode);
    EXPECT_TRUE(s == GCOMP_ERR_INVALID_ARG || s == GCOMP_ERR_UNSUPPORTED)
        << s;
    EXPECT_EQ(ob.used, 0u);
  }
}

struct Variant {
  const char * name;
  uint64_t threads;
};

void run(const std::string & method, const Variant & v) {
  SCOPED_TRACE(method + " " + v.name);
  gcomp_registry_t * reg = gcomp_registry_default();
  gcomp_options_t * options = nullptr;
  if (v.threads > 1) {
    ASSERT_EQ(gcomp_options_create(&options), GCOMP_OK);
    ASSERT_EQ(gcomp_options_set_uint64(options, "threads.count", v.threads),
        GCOMP_OK);
    if (method == "xz") {
      ASSERT_EQ(gcomp_options_set_uint64(options, "xz.block_size", 40000),
          GCOMP_OK);
    }
  }
  // A method that has no threads.count refuses the option.
  gcomp_encoder_t * probe = nullptr;
  const gcomp_status_t made =
      gcomp_encoder_create(reg, method.c_str(), options, &probe);
  gcomp_encoder_destroy(probe);
  if (v.threads > 1 && made == GCOMP_ERR_INVALID_ARG) {
    gcomp_options_destroy(options);
    return;
  }
  ASSERT_EQ(made, GCOMP_OK);

  // How much room the first finish() gets decides which part of the end is
  // left draining: none, a byte of the first piece, or somewhere inside.
  for (const auto & [size, first_room] : {std::pair<size_t, size_t>{0, 0},
           {0, 1}, {100, 0}, {100, 1}, {100, 13}, {300000, 0}, {300000, 1},
           {300000, 13}, {300000, 5000}}) {
    SCOPED_TRACE(std::to_string(size) + " bytes, room " +
        std::to_string(first_room));
    const std::vector<uint8_t> data = sample(size);
    std::vector<uint8_t> want(size * 3 + 70000), got(want.size());
    size_t want_n = 0;
    // What the stream is when nothing is offered after finish().
    for (int refused = 0; refused < 2; refused++) {
      std::vector<uint8_t> & out = refused ? got : want;
      gcomp_encoder_t * e = nullptr;
      ASSERT_EQ(gcomp_encoder_create(reg, method.c_str(), options, &e),
          GCOMP_OK);
      gcomp_buffer_t in = {(void *)data.data(), data.size(), 0};
      size_t used = 0;
      while (in.used < in.size) {
        gcomp_buffer_t ob = {out.data(), out.size(), used};
        ASSERT_EQ(gcomp_encoder_update(e, &in, &ob), GCOMP_OK);
        used = ob.used;
      }
      gcomp_buffer_t ob = {out.data(), used + first_room, used};
      const gcomp_status_t s = gcomp_encoder_finish(e, &ob);
      used = ob.used;
      ASSERT_TRUE(s == GCOMP_OK || s == GCOMP_ERR_LIMIT) << s;
      if (refused && s == GCOMP_ERR_LIMIT) {
        expect_refused(e, "while draining");
      }
      if (s == GCOMP_ERR_LIMIT) {
        finish_rest(e, out, used);
      }
      if (refused) {
        expect_refused(e, "after finishing");
        EXPECT_EQ(used, want_n);
        EXPECT_TRUE(std::equal(got.begin(), got.begin() + used, want.begin()));
        // reset() takes input again.
        ASSERT_EQ(gcomp_encoder_reset(e), GCOMP_OK);
        gcomp_buffer_t again = {(void *)data.data(), data.size(), 0};
        gcomp_buffer_t o2 = {got.data(), got.size(), 0};
        EXPECT_EQ(gcomp_encoder_update(e, &again, &o2), GCOMP_OK);
        EXPECT_TRUE(again.used > 0 || data.empty());
      }
      else {
        want_n = used;
      }
      gcomp_encoder_destroy(e);
    }
  }
  gcomp_options_destroy(options);
}

} // namespace

TEST(Finishing, EveryEncoderRefusesInputOnceFinishHasBeenCalled) {
  const std::vector<std::string> names = method_names();
  ASSERT_GE(names.size(), 20u);
  for (const std::string & method : names) {
    run(method, {"one thread", 1});
    run(method, {"threads", 4});
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
