/**
 * @file test_decoder_memory.cpp
 *
 * What a tiny file can make a decoder allocate.
 *
 * Several formats state in a header how much memory the decoder will want, and
 * nothing makes the header tell the truth. Each case here is a file of under
 * two hundred bytes (four thousand for xz with threads) that asks for as much as its
 * format can ask for, decoded with no options, and the most that was allocated at
 * one time is held to a figure. The figures are the ones in
 * documentation/api/limits.md.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "failing_allocator.h"
#include "methods/xz/xz_internal.h"

#include <ghoti.io/compress/brotli.h>
#include <ghoti.io/compress/bzip2.h>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/deflate.h>
#include <ghoti.io/compress/deflate64.h>
#include <ghoti.io/compress/gzip.h>
#include <ghoti.io/compress/implode.h>
#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/lz4.h>
#include <ghoti.io/compress/lzma.h>
#include <ghoti.io/compress/lzw.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/ppmd.h>
#include <ghoti.io/compress/reduce.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/rle.h>
#include <ghoti.io/compress/shrink.h>
#include <ghoti.io/compress/stream.h>
#include <ghoti.io/compress/xz.h>
#include <ghoti.io/compress/zlib.h>
#include <ghoti.io/compress/zstd.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;
using Set = std::function<void(gcomp_options_t *)>;

constexpr size_t kKiB = 1024;
constexpr size_t kMiB = 1024 * kKiB;
/** The largest window the LZMA family's decoders take at the defaults. */
constexpr uint32_t kLargestDictionary = 0x60000000u;

/** A registry of every method over an allocator that keeps count. */
class Counted {
public:
  Counted() {
    EXPECT_EQ(gcomp_registry_create(memory.allocator(), &reg), GCOMP_OK);
    for (auto * add : {&gcomp_method_brotli_register, &gcomp_method_bzip2_register,
             &gcomp_method_deflate_register, &gcomp_method_deflate64_register,
             &gcomp_method_gzip_register, &gcomp_method_implode_register,
             &gcomp_method_lz4_register, &gcomp_method_lzma_register,
             &gcomp_method_lzma2_register, &gcomp_method_lzw_register,
             &gcomp_method_ppmd7_register, &gcomp_method_ppmd8_register,
             &gcomp_method_reduce_register, &gcomp_method_rle_register,
             &gcomp_method_shrink_register, &gcomp_method_xz_register,
             &gcomp_method_zlib_register, &gcomp_method_zstd_register}) {
      EXPECT_EQ(add(reg), GCOMP_OK);
    }
  }
  ~Counted() { gcomp_registry_destroy(reg); }
  Counted(const Counted &) = delete;
  Counted & operator=(const Counted &) = delete;

  FailingAllocator memory;
  gcomp_registry_t * reg = nullptr;
};

struct Outcome {
  gcomp_status_t status = GCOMP_ERR_INTERNAL;
  uint64_t produced = 0;
  size_t peak = 0;
};

/** Decode @p data, throwing the output away, and see what that allocated. */
Outcome decode(const char * method, const Bytes & data, const Set & set = {}) {
  Outcome r;
  Counted c;
  gcomp_options_t * o = nullptr;
  if (set) {
    EXPECT_EQ(gcomp_options_create(&o), GCOMP_OK);
    set(o);
  }
  gcomp_decoder_t * dec = nullptr;
  r.status = gcomp_decoder_create(c.reg, method, o, &dec);
  gcomp_options_destroy(o);
  Bytes room(kMiB);
  gcomp_buffer_t in = {data.data(), data.size(), 0};
  while (r.status == GCOMP_OK) {
    gcomp_buffer_t to = {room.data(), room.size(), 0};
    const size_t before = in.used;
    r.status = gcomp_decoder_update(dec, &in, &to);
    r.produced += to.used;
    if (to.used == 0 && in.used == before) {
      break;
    }
  }
  while (r.status == GCOMP_OK) {
    gcomp_buffer_t to = {room.data(), room.size(), 0};
    const gcomp_status_t f = gcomp_decoder_finish(dec, &to);
    r.produced += to.used;
    if (f == GCOMP_OK) {
      break;
    }
    if (f != GCOMP_ERR_LIMIT || to.used < to.size) {
      r.status = f;
    }
  }
  gcomp_decoder_destroy(dec);
  r.peak = c.memory.peak_bytes();
  return r;
}

Bytes encode(const char * method, const Bytes & data, const Set & set = {}) {
  gcomp_options_t * o = nullptr;
  if (set) {
    EXPECT_EQ(gcomp_options_create(&o), GCOMP_OK);
    set(o);
  }
  Bytes out(data.size() + 4096);
  size_t n = 0;
  EXPECT_EQ(gcomp_encode_buffer(gcomp_registry_default(), method, o, data.data(),
                data.size(), out.data(), out.size(), &n),
      GCOMP_OK)
      << method;
  gcomp_options_destroy(o);
  out.resize(n);
  return out;
}

void put_le32(Bytes & b, size_t at, uint32_t v) {
  for (size_t i = 0; i < 4; i++) {
    b[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
}

/** @p z, a .lzma file, with a header that claims a dictionary of @p size. */
Bytes claim_lzma(Bytes z, uint32_t size) {
  put_le32(z, 1, size);
  return z;
}

/** @p z, an xz file, with a first block that claims the largest dictionary. */
Bytes claim_xz(Bytes z) {
  const size_t header = (static_cast<size_t>(z[12]) + 1) * 4;
  for (size_t i = 14; i + 2 < 12 + header - 4; i++) {
    if (z[i] == 0x21 && z[i + 1] == 0x01) {  // LZMA2, one byte of properties
      z[i + 2] = 37;                         // 3 << 29
      put_le32(z, 12 + header - 4, xz_crc32(z.data() + 12, header - 4));
      return z;
    }
  }
  ADD_FAILURE() << "no LZMA2 filter in the block's header";
  return z;
}

/** An xz block of @p chunks LZMA2 chunks that each hold a byte and claim 2 MiB. */
Bytes xz_of_claims(size_t chunks) {
  Bytes z = encode("xz", {'a'});
  z.resize(12 + (static_cast<size_t>(z[12]) + 1) * 4);
  for (size_t i = 0; i < chunks; i++) {
    z.insert(z.end(), {static_cast<uint8_t>(i == 0 ? 0xFF : 0x9F), 0xFF, 0xFF, 0, 0});
    if (i == 0) {
      z.push_back(0x5D);
    }
    z.push_back(0);
  }
  z.insert(z.end(), 32, 0);  // the end of the data, padding, and a check
  return z;
}

const Bytes kOne = {'a'};

} // namespace

TEST(DecoderMemory, ATinyFileCannotAskForMuch) {
  // Properties lc 8, lp 4, pb 4; the largest dictionary; no size; the coder's start.
  Bytes lzma(13 + 24, 0);
  lzma[0] = 224;
  put_le32(lzma, 1, kLargestDictionary);
  std::fill(lzma.begin() + 5, lzma.begin() + 13, 0xFF);

  const struct {
    const char * method;
    Bytes file;
    size_t at_most;
  } cases[] = {
      {"brotli", {0x3F}, 17 * kMiB},  // a window of 24 bits, and nothing in it
      {"bzip2", encode("bzip2", kOne, [](gcomp_options_t * o) {
         gcomp_options_set_int64(o, "bzip2.level", 9);
       }), 4 * kMiB},
      {"deflate", encode("deflate", kOne), 256 * kKiB},
      {"deflate64", encode("deflate64", kOne), 256 * kKiB},
      {"gzip", encode("gzip", kOne), 256 * kKiB},
      {"implode", encode("implode", kOne), 256 * kKiB},
      {"lz4", encode("lz4", kOne, [](gcomp_options_t * o) {
         gcomp_options_set_uint64(o, "lz4.block_size", 4 * kMiB);
       }), 9 * kMiB},
      {"lzma", lzma, 7 * kMiB},
      {"lzma2", encode("lzma2", kOne), kMiB},
      {"lzw", encode("lzw", kOne), 256 * kKiB},
      {"ppmd7", encode("ppmd7", kOne), 17 * kMiB},
      {"ppmd8", encode("ppmd8", kOne), 17 * kMiB},
      {"reduce", encode("reduce", kOne), 256 * kKiB},
      {"rle", encode("rle", kOne), 256 * kKiB},
      {"shrink", encode("shrink", kOne), 256 * kKiB},
      {"xz", claim_xz(encode("xz", kOne)), kMiB},
      {"zlib", encode("zlib", kOne), 256 * kKiB},
      // A frame with a window of 128 MiB and a block of one byte.
      {"zstd", {0x28, 0xB5, 0x2F, 0xFD, 0x00, 0x88, 0x09, 0x00, 0x00, 'a'},
          129 * kMiB},
  };
  for (const auto & c : cases) {
    ASSERT_LE(c.file.size(), 200u) << c.method;
    const Outcome r = decode(c.method, c.file);
    std::printf("%-10s %3zu bytes: %10zu allocated, status %d, produced %llu\n",
        c.method, c.file.size(), r.peak, static_cast<int>(r.status),
        static_cast<unsigned long long>(r.produced));
    EXPECT_LE(r.peak, c.at_most) << c.method;
  }
}

/** The LZMA family's window is what has been produced, whatever was claimed. */
TEST(DecoderMemory, ADictionaryIsTakenAsItIsFilled) {
  for (size_t n : {size_t{1}, size_t{4}, size_t{16}}) {
    const Bytes zeros(n * kMiB, 0);
    const struct {
      const char * method;
      Bytes file;
    } cases[] = {
        {"lzma", claim_lzma(encode("lzma", zeros, [](gcomp_options_t * o) {
           gcomp_options_set_int64(o, "lzma.preset", 1);
         }), kLargestDictionary)},
        {"lzma2", encode("lzma2", zeros)},
        {"xz", claim_xz(encode("xz", zeros))},
    };
    for (const auto & c : cases) {
      const Outcome r = decode(c.method, c.file);
      std::printf("%-10s %6zu bytes: %10zu allocated, produced %llu\n", c.method,
          c.file.size(), r.peak, static_cast<unsigned long long>(r.produced));
      EXPECT_EQ(r.status, GCOMP_OK) << c.method;
      EXPECT_EQ(r.produced, n * kMiB) << c.method;
      EXPECT_LE(r.peak, 2 * n * kMiB + kMiB) << c.method;
    }
  }
}

/** With threads a block's room is made at once, so its claim is held to limits. */
TEST(DecoderMemory, WithThreadsAnXzBlockCannotClaimWhatItsBytesCannotMake) {
  const Bytes z = xz_of_claims(500);  // 3.5 KB, a gigabyte
  const struct {
    uint64_t output, ratio;
    size_t at_most;
  } cases[] = {
      {GCOMP_DEFAULT_MAX_OUTPUT_BYTES, GCOMP_XZ_MAX_EXPANSION_RATIO, 2 * kMiB},
      {0, GCOMP_XZ_MAX_EXPANSION_RATIO, 2 * kMiB},
      {10 * kMiB, 0, 12 * kMiB},
  };
  for (const auto & c : cases) {
    const Outcome r = decode("xz", z, [&](gcomp_options_t * o) {
      gcomp_options_set_uint64(o, "threads.count", 4);
      gcomp_options_set_uint64(o, "limits.max_output_bytes", c.output);
      gcomp_options_set_uint64(o, "limits.max_expansion_ratio", c.ratio);
    });
    std::printf("xz, threads: %zu bytes: %zu allocated, status %d\n", z.size(),
        r.peak, static_cast<int>(r.status));
    EXPECT_NE(r.status, GCOMP_OK);
    EXPECT_LE(r.peak, c.at_most) << "limit " << c.output << " ratio " << c.ratio;
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
