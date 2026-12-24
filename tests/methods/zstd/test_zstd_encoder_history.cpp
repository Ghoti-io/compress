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
 * @file test_zstd_encoder_history.cpp
 *
 * Inputs the encoder once answered with success and a frame that decoded to
 * something else, wrote past a buffer, or did not decode at all.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/stream.h>
#include <gtest/gtest.h>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

struct Options {
  gcomp_options_t * o = nullptr;
  Options() { EXPECT_EQ(gcomp_options_create(&o), GCOMP_OK); }
  ~Options() { gcomp_options_destroy(o); }
  Options & u(const char * k, uint64_t v) {
    EXPECT_EQ(gcomp_options_set_uint64(o, k, v), GCOMP_OK) << k;
    return *this;
  }
  Options & i(const char * k, int64_t v) {
    EXPECT_EQ(gcomp_options_set_int64(o, k, v), GCOMP_OK) << k;
    return *this;
  }
};

Bytes noise(size_t n, uint32_t seed = 1) {
  Bytes v(n);
  uint32_t x = 2463534242u + seed;
  for (size_t i = 0; i < n; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    v[i] = (uint8_t)(x >> 8);
  }
  return v;
}

Bytes letters(size_t n) {
  Bytes v = noise(n);
  for (uint8_t & b : v) {
    b = (uint8_t)('a' + (b & 15));
  }
  return v;
}

Bytes decode(const Bytes & z, size_t expect, gcomp_options_t * o = nullptr) {
  Bytes out(expect + 4096);
  size_t n = 0;
  const gcomp_status_t s = gcomp_decode_buffer(
      nullptr, "zstd", o, z.data(), z.size(), out.data(), out.size(), &n);
  EXPECT_EQ(s, GCOMP_OK) << gcomp_status_to_string(s);
  out.resize(s == GCOMP_OK ? n : 0);
  return out;
}

void expectRoundTrip(const Bytes & in, gcomp_options_t * o) {
  Bytes z(in.size() + in.size() / 4 + 8192);
  size_t n = 0;
  ASSERT_EQ(gcomp_encode_buffer(nullptr, "zstd", o, in.data(), in.size(),
                z.data(), z.size(), &n),
      GCOMP_OK);
  z.resize(n);
  EXPECT_TRUE(decode(z, in.size()) == in);
}

struct Encoder {
  gcomp_encoder_t * e = nullptr;
  Bytes out = Bytes(1u << 20);
  gcomp_buffer_t ob = {nullptr, 0, 0};
  explicit Encoder(gcomp_options_t * o) {
    EXPECT_EQ(
        gcomp_encoder_create(gcomp_registry_default(), "zstd", o, &e), GCOMP_OK);
    ob = {out.data(), out.size(), 0};
  }
  ~Encoder() { gcomp_encoder_destroy(e); }
  gcomp_status_t update(const uint8_t * p, size_t n) {
    gcomp_buffer_t ib = {p, n, 0};
    return gcomp_encoder_update(e, &ib, &ob);
  }
  Bytes bytes() const { return Bytes(out.begin(), out.begin() + ob.used); }
};

TEST(ZstdEncoderHistory, AnRleBlockCountsAsHistory) {
  const size_t block = 128u * 1024u;
  Bytes in = letters(block);
  in.insert(in.end(), block, 0);
  in.insert(in.end(), in.begin(), in.begin() + block);
  for (int level : {1, 3, 9, 19}) {
    Options o;
    o.i("zstd.level", level);
    expectRoundTrip(in, o.o);
  }
}

TEST(ZstdEncoderHistory, BlocksTooSmallToSearchCountAsHistory) {
  const Bytes a = letters(3000);
  Encoder enc(nullptr);
  Bytes in;
  auto put = [&](size_t from, size_t n) {
    ASSERT_EQ(enc.update(a.data() + from, n), GCOMP_OK);
    ASSERT_EQ(gcomp_encoder_flush(enc.e, &enc.ob, GCOMP_FLUSH_SYNC), GCOMP_OK);
    in.insert(in.end(), a.begin() + from, a.begin() + from + n);
  };
  put(0, 1000);
  for (size_t i = 0; i < 10; i++) {
    put(1000 + i * 3, 1 + i % 3);
  }
  put(0, 1000);
  ASSERT_EQ(gcomp_encoder_finish(enc.e, &enc.ob), GCOMP_OK);
  EXPECT_TRUE(decode(enc.bytes(), in.size()) == in);
}

TEST(ZstdEncoderHistory, ARawBlockLeavesTheRepeatOffsetsAlone) {
  // One short match in a block that is stored, then a block that is not.
  Bytes in(256u * 1024u);
  uint64_t x = 12345;
  for (uint8_t & b : in) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    b = (uint8_t)(x >> 32);
  }
  std::memcpy(in.data() + 3000, in.data() + 1000, 6);
  for (size_t i = 128u * 1024u; i < in.size(); i++) {
    if (i % 60 != 0) {
      in[i] = in[i - 2000];
    }
  }
  for (int level : {1, 3, 9, 19}) {
    Options o;
    o.i("zstd.level", level);
    expectRoundTrip(in, o.o);
  }
}

TEST(ZstdEncoderHistory, ParallelJobsOfSmallBlocksFitTheirBuffers) {
  for (uint64_t job : {65700u, 1u << 20}) {
    Options o;
    o.u("threads.count", 2).u("zstd.window_log", 10).u("zstd.job_size", job);
    expectRoundTrip(noise(600000), o.o);
  }
}

/**
 * A raw-content dictionary leaves the repeat offsets at 1, 4 and 8, and a
 * first block may name them before it has written any offset of its own.
 */
TEST(ZstdEncoderHistory, ARawDictionaryStartsWithTheFramesRepeatOffsets) {
  uint64_t x = 0;
  auto rn = [&x](size_t n) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (size_t)(x % n);
  };
  auto gen = [&rn](size_t n) {
    Bytes v(n);
    size_t i = 0;
    const size_t alphabet = 2 + rn(250);
    while (i < n) {
      const size_t kind = rn(4);
      const size_t len = std::min(n - i, 1 + rn(kind == 0 ? 40 : 600));
      if (kind == 1 && i > 10) {
        const size_t back = 1 + rn(std::min<size_t>(i, 60000));
        for (size_t k = 0; k < len; k++) {
          v[i + k] = v[i + k - back];
        }
      }
      else if (kind == 2) {
        std::memset(v.data() + i, (int)rn(alphabet), len);
      }
      else {
        for (size_t k = 0; k < len; k++) {
          v[i + k] = (uint8_t)rn(alphabet);
        }
      }
      i += len;
    }
    return v;
  };
  for (int level : {3, 9, 19}) {
    for (int round = 0; round < 8; round++) {
      x = 1000 + (uint64_t)round * 77;
      const Bytes dict = gen(40000);
      const Bytes in = gen(40000);
      Options o;
      o.i("zstd.level", level);
      ASSERT_EQ(gcomp_options_set_bytes(
                    o.o, "zstd.dictionary", dict.data(), dict.size()),
          GCOMP_OK);
      Bytes z(in.size() * 2);
      size_t n = 0;
      ASSERT_EQ(gcomp_encode_buffer(nullptr, "zstd", o.o, in.data(),
                    in.size(), z.data(), z.size(), &n),
          GCOMP_OK);
      z.resize(n);
      ASSERT_TRUE(decode(z, in.size(), o.o) == in)
          << "level " << level << " round " << round;
    }
  }
}

TEST(ZstdEncoderHistory, ADeclaredContentSizeThatIsWrongIsAnError) {
  const Bytes in = letters(200000);
  for (uint64_t declared : {1u, 1000u, 300000u}) {
    for (uint64_t threads : {1u, 2u}) {
      Options o;
      o.u("zstd.content_size", declared).u("threads.count", threads);
      Bytes z(1u << 20);
      size_t n = 0;
      EXPECT_EQ(gcomp_encode_buffer(nullptr, "zstd", o.o, in.data(),
                    in.size(), z.data(), z.size(), &n),
          GCOMP_ERR_INVALID_ARG)
          << declared << " " << threads;
    }
  }
}

TEST(ZstdEncoderHistory, AContentSizeSurvivesResetAfterAFullFlush) {
  const Bytes in = letters(5000);
  Options o;
  o.u("zstd.content_size", in.size());
  Encoder enc(o.o);
  ASSERT_EQ(enc.update(in.data(), in.size()), GCOMP_OK);
  ASSERT_EQ(gcomp_encoder_flush(enc.e, &enc.ob, GCOMP_FLUSH_FULL), GCOMP_OK);
  ASSERT_EQ(gcomp_encoder_reset(enc.e), GCOMP_OK);
  enc.ob.used = 0;
  ASSERT_EQ(enc.update(in.data(), in.size()), GCOMP_OK);
  ASSERT_EQ(gcomp_encoder_finish(enc.e, &enc.ob), GCOMP_OK);
  EXPECT_TRUE(decode(enc.bytes(), in.size()) == in);
}

TEST(ZstdEncoderHistory, AFullFlushBeforeTheDeclaredSizeIsRefused) {
  const Bytes in = letters(5000);
  Options o;
  o.u("zstd.content_size", in.size());
  Encoder enc(o.o);
  ASSERT_EQ(enc.update(in.data(), 100), GCOMP_OK);
  EXPECT_EQ(gcomp_encoder_flush(enc.e, &enc.ob, GCOMP_FLUSH_FULL),
      GCOMP_ERR_INVALID_ARG);
}

TEST(ZstdEncoderHistory, NoInputIsTakenAfterFinish) {
  const Bytes in = letters(2000);
  Encoder enc(nullptr);
  enc.ob.size = 10;
  ASSERT_EQ(enc.update(in.data(), 1000), GCOMP_OK);
  ASSERT_EQ(gcomp_encoder_finish(enc.e, &enc.ob), GCOMP_ERR_LIMIT);
  enc.ob.size = enc.out.size();
  EXPECT_EQ(enc.update(in.data() + 1000, 1000), GCOMP_ERR_INVALID_ARG);
}

/** Under the sanitizers, what the failed create kept is a leak. */
TEST(ZstdEncoderHistory, ARefusedSeekableEncoderCleansUp) {
  Options o;
  ASSERT_EQ(gcomp_options_set_bool(o.o, "zstd.seekable", 1), GCOMP_OK);
  o.u("limits.max_memory_bytes", 4096);
  gcomp_encoder_t * e = nullptr;
  EXPECT_NE(gcomp_encoder_create(gcomp_registry_default(), "zstd", o.o, &e),
      GCOMP_OK);
}

TEST(ZstdEncoderHistory, AMemoryLimitHoldsForParallelJobsToo) {
  Options o;
  o.u("threads.count", 4).u("zstd.job_size", 16u << 20).u(
      "limits.max_memory_bytes", 4u << 20);
  gcomp_encoder_t * e = nullptr;
  EXPECT_EQ(gcomp_encoder_create(gcomp_registry_default(), "zstd", o.o, &e),
      GCOMP_ERR_LIMIT);
  gcomp_encoder_destroy(e);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
