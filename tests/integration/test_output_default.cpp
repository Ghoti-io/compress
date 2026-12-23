/**
 * @file test_output_default.cpp
 *
 * A decoder that is told nothing stops at 512 MiB, whatever the method.
 *
 * Brotli, bzip2, xz, LZMA, LZMA2, PPMd, Deflate64 and the old ZIP methods had no
 * such default: a caller that set nothing and wrote the output somewhere as it
 * came had no bound but the format's, which for bzip2 is two and a half million
 * to one. The rest had it, and the table here is all of them, so that a method
 * added later without one is seen to be missing.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/method.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr size_t kMiB = 1024u * 1024u;
constexpr uint64_t kDefault = GCOMP_DEFAULT_MAX_OUTPUT_BYTES;

/** Every method that can write more than it reads. */
struct Method {
  const char * name;
  /** Its encoder keeps the whole input, so a large stream is made another way. */
  bool buffers = false;
};
const Method kMethods[] = {{"brotli"}, {"bzip2"}, {"deflate"}, {"deflate64"},
    {"gzip"}, {"implode", true}, {"lz4"}, {"lzma"}, {"lzma2"}, {"lzw"},
    {"ppmd7"}, {"ppmd8"}, {"reduce", true}, {"rle"}, {"shrink"}, {"xz"},
    {"zlib"}, {"zstd"}};

/** Sanitizers and Valgrind make half a gigabyte for each method take minutes. */
bool too_slow_here() {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
  return true;
#else
  const char * v = std::getenv("GCOMP_UNDER_VALGRIND");
  return v != nullptr && v[0] == '1';
#endif
}

/** @p n zeros, given to the encoder a megabyte at a time. */
std::vector<uint8_t> encode_zeros(const char * method, uint64_t n) {
  std::vector<uint8_t> out;
  gcomp_encoder_t * enc = nullptr;
  if (gcomp_encoder_create(gcomp_registry_default(), method, nullptr, &enc) !=
      GCOMP_OK) {
    return out;
  }
  const std::vector<uint8_t> zeros(kMiB, 0);
  std::vector<uint8_t> room(kMiB);
  gcomp_status_t s = GCOMP_OK;
  while (n > 0 && s == GCOMP_OK) {
    gcomp_buffer_t in = {
        zeros.data(), (size_t)std::min<uint64_t>(n, zeros.size()), 0};
    while (in.used < in.size && s == GCOMP_OK) {
      gcomp_buffer_t to = {room.data(), room.size(), 0};
      s = gcomp_encoder_update(enc, &in, &to);
      out.insert(out.end(), room.data(), room.data() + to.used);
    }
    n -= in.size;
  }
  while (s == GCOMP_OK) {
    gcomp_buffer_t to = {room.data(), room.size(), 0};
    const gcomp_status_t f = gcomp_encoder_finish(enc, &to);
    out.insert(out.end(), room.data(), room.data() + to.used);
    if (f == GCOMP_OK) {
      break;
    }
    if (f != GCOMP_ERR_LIMIT || to.used == 0) {
      s = f;
    }
  }
  gcomp_encoder_destroy(enc);
  if (s != GCOMP_OK) {
    out.clear();
  }
  return out;
}

/**
 * A stream of zeros made @p times as long without an encoder that would have to
 * hold what it says.
 *
 * Its middle is one match code after another, the same bits each time, so the
 * bytes repeat with a short period and a whole number of periods can be put in
 * again as often as one likes. Only for formats without a length or a checksum
 * at the end.
 */
std::vector<uint8_t> stretched(const std::vector<uint8_t> & s, size_t times) {
  const size_t a = s.size() / 4, b = s.size() * 3 / 4;
  size_t period = 1;
  while (period < 4096 &&
      !std::equal(s.begin() + (ptrdiff_t)(a + period), s.begin() + (ptrdiff_t)b,
          s.begin() + (ptrdiff_t)a)) {
    period++;
  }
  std::vector<uint8_t> out;
  if (period == 4096) {
    return out;
  }
  const size_t whole = (b - a) / period * period;
  const auto from = s.begin() + (ptrdiff_t)a;
  out.assign(s.begin(), from);
  for (size_t i = 0; i < times; i++) {
    out.insert(out.end(), from, from + (ptrdiff_t)whole);
  }
  out.insert(out.end(), from, s.end());
  return out;
}

struct Decoded {
  gcomp_status_t status = GCOMP_ERR_INTERNAL;
  uint64_t produced = 0;
};

/** Decode as a program does that writes the output somewhere as it comes. */
Decoded decode_away(const char * method, const std::vector<uint8_t> & data,
    const uint64_t * max_output) {
  Decoded d;
  gcomp_options_t * o = nullptr;
  if (max_output != nullptr) {
    if (gcomp_options_create(&o) != GCOMP_OK ||
        gcomp_options_set_uint64(o, "limits.max_output_bytes", *max_output) !=
            GCOMP_OK) {
      gcomp_options_destroy(o);
      return d;
    }
  }
  gcomp_decoder_t * dec = nullptr;
  d.status =
      gcomp_decoder_create(gcomp_registry_default(), method, o, &dec);
  gcomp_options_destroy(o);
  std::vector<uint8_t> room(kMiB);
  gcomp_buffer_t in = {data.data(), data.size(), 0};
  while (d.status == GCOMP_OK) {
    gcomp_buffer_t to = {room.data(), room.size(), 0};
    const size_t before = in.used;
    d.status = gcomp_decoder_update(dec, &in, &to);
    d.produced += to.used;
    if (to.used == 0 && in.used == before) {
      break;
    }
  }
  while (d.status == GCOMP_OK) {
    gcomp_buffer_t to = {room.data(), room.size(), 0};
    const gcomp_status_t f = gcomp_decoder_finish(dec, &to);
    d.produced += to.used;
    if (f == GCOMP_OK) {
      break;
    }
    // With the buffer full it is asking for more room, and otherwise it is the
    // limit.
    if (f != GCOMP_ERR_LIMIT || to.used < to.size) {
      d.status = f;
    }
  }
  gcomp_decoder_destroy(dec);
  return d;
}

} // namespace

TEST(OutputDefault, EveryMethodSaysWhatItIs) {
  for (const Method & m : kMethods) {
    const gcomp_method_t * method =
        gcomp_registry_find(gcomp_registry_default(), m.name);
    ASSERT_NE(method, nullptr) << m.name;
    const gcomp_option_schema_t * o = nullptr;
    ASSERT_EQ(
        gcomp_method_get_option_schema(method, "limits.max_output_bytes", &o),
        GCOMP_OK)
        << m.name;
    EXPECT_TRUE(o->has_default) << m.name;
    EXPECT_EQ(o->default_value.ui64, kDefault) << m.name;
  }
  // The filters write what they read, and have no such option.
  for (const char * name : {"bcj", "delta"}) {
    const gcomp_option_schema_t * o = nullptr;
    EXPECT_NE(gcomp_method_get_option_schema(
                  gcomp_registry_find(gcomp_registry_default(), name),
                  "limits.max_output_bytes", &o),
        GCOMP_OK)
        << name;
  }
}

/** As compressible as the format's encoder can make it, and not refused. */
TEST(OutputDefault, AnExtremeFileThatIsNotTooLargePasses) {
  const uint64_t n = too_slow_here() ? 2 * kMiB : 32 * kMiB;
  for (const Method & m : kMethods) {
    const std::vector<uint8_t> enc = encode_zeros(m.name, n);
    ASSERT_FALSE(enc.empty()) << m.name;
    const Decoded d = decode_away(m.name, enc, nullptr);
    EXPECT_EQ(d.status, GCOMP_OK) << m.name << " after " << d.produced;
    // Without its size, a reduce or implode stream may end in a byte or two
    // made of the padding.
    EXPECT_GE(d.produced, n) << m.name;
    EXPECT_LE(d.produced, n + (m.buffers ? 8 : 0)) << m.name;
  }
}

/** One small file for each method, that holds a little more than the default. */
TEST(OutputDefault, ASmallFileStopsThereUnlessTheCallerRaisesTheLimit) {
  if (too_slow_here()) {
    GTEST_SKIP() << "half a gigabyte for each method";
  }
  constexpr size_t kCount = std::size(kMethods);
  struct Outcome {
    size_t size = 0;
    Decoded told_nothing, raised, unlimited;
  };
  std::vector<Outcome> outcomes(kCount);
  std::atomic<size_t> next{0};
  const auto work = [&] {
    for (size_t i; (i = next++) < kCount;) {
      const Method & m = kMethods[i];
      Outcome & o = outcomes[i];
      const std::vector<uint8_t> bomb = m.buffers
          ? stretched(encode_zeros(m.name, 4 * kMiB), 260)
          : encode_zeros(m.name, kDefault + kMiB);
      o.size = bomb.size();
      o.told_nothing = decode_away(m.name, bomb, nullptr);
      const uint64_t raised = 2 * kDefault, none = 0;
      o.raised = decode_away(m.name, bomb, &raised);
      o.unlimited = decode_away(m.name, bomb, &none);
    }
  };
  std::vector<std::thread> threads;
  for (unsigned t = 0;
      t < std::min(4u, std::max(1u, std::thread::hardware_concurrency()));
      t++) {
    threads.emplace_back(work);
  }
  for (std::thread & t : threads) {
    t.join();
  }

  for (size_t i = 0; i < kCount; i++) {
    const Method & m = kMethods[i];
    const Outcome & o = outcomes[i];
    ASSERT_GT(o.size, 0u) << m.name;
    EXPECT_LT(o.size, 20 * kMiB) << m.name << ": not a small file";
    EXPECT_EQ(o.told_nothing.status, GCOMP_ERR_LIMIT) << m.name;
    EXPECT_LE(o.told_nothing.produced, kDefault) << m.name;
    EXPECT_GT(o.told_nothing.produced, kDefault - kMiB) << m.name;
    EXPECT_EQ(o.raised.status, GCOMP_OK)
        << m.name << " after " << o.raised.produced;
    if (m.buffers) {
      EXPECT_GT(o.raised.produced, kDefault) << m.name;
    }
    else {
      EXPECT_EQ(o.raised.produced, kDefault + kMiB) << m.name;
    }
    EXPECT_EQ(o.unlimited.status, GCOMP_OK) << m.name;
    EXPECT_EQ(o.unlimited.produced, o.raised.produced) << m.name;
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
