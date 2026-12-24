/**
 * @file
 *
 * A flush that runs out of output has to be finished before more input is
 * taken. Every registered method is interrupted part way through one, then
 * carried on in both of the ways allowed.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/method.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
extern "C" {
#include "core/registry_internal.h"
}
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

Bytes mixed(size_t n) {
  Bytes v(n);
  uint32_t x = 2463534242u;
  for (size_t i = 0; i < n; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    v[i] = (i / 3000) % 2 ? (uint8_t)x : (uint8_t)("abcab d"[x % 7]);
  }
  return v;
}

/// Drive finish() or flush() to completion, 4096 bytes of room at a time.
gcomp_status_t drain(
    gcomp_encoder_t * e, Bytes & z, const gcomp_flush_t * mode) {
  uint8_t buf[4096];
  for (int i = 0; i < 100000; i++) {
    gcomp_buffer_t out = {buf, sizeof(buf), 0};
    const gcomp_status_t s = mode ? gcomp_encoder_flush(e, &out, *mode)
                                  : gcomp_encoder_finish(e, &out);
    z.insert(z.end(), buf, buf + out.used);
    if (s != GCOMP_ERR_LIMIT) {
      return s;
    }
  }
  return GCOMP_ERR_INTERNAL;
}

gcomp_status_t feed(
    gcomp_encoder_t * e, const uint8_t * data, size_t n, Bytes & z) {
  gcomp_buffer_t in = {const_cast<uint8_t *>(data), n, 0};
  uint8_t buf[4096];
  while (in.used < in.size) {
    gcomp_buffer_t out = {buf, sizeof(buf), 0};
    const gcomp_status_t s = gcomp_encoder_update(e, &in, &out);
    z.insert(z.end(), buf, buf + out.used);
    if (s != GCOMP_OK) {
      return s;
    }
  }
  return GCOMP_OK;
}

using Configure = void (*)(gcomp_options_t *);

void interrupted(const char * method, gcomp_flush_t mode, bool retry,
    Configure configure = nullptr) {
  SCOPED_TRACE(std::string(method) + (mode == GCOMP_FLUSH_FULL ? " full" : "") +
      (retry ? " retried" : " finished"));
  gcomp_registry_t * reg = gcomp_registry_default();
  const Bytes data = mixed(200000);
  const size_t first = 150000;
  gcomp_encoder_t * e = nullptr;
  gcomp_options_t * eo = nullptr;
  ASSERT_EQ(gcomp_options_create(&eo), GCOMP_OK);
  if (configure) {
    configure(eo);
  }
  ASSERT_EQ(gcomp_encoder_create(reg, method, eo, &e), GCOMP_OK);
  gcomp_options_destroy(eo);
  Bytes z;
  ASSERT_EQ(feed(e, data.data(), first, z), GCOMP_OK);

  // Room for one RLE packet, the smallest any method accepts.
  uint8_t small[129];
  gcomp_buffer_t out = {small, sizeof(small), 0};
  gcomp_status_t s = gcomp_encoder_flush(e, &out, mode);
  z.insert(z.end(), small, small + out.used);
  if (s == GCOMP_ERR_UNSUPPORTED) {
    gcomp_encoder_destroy(e);
    return;
  }
  ASSERT_TRUE(s == GCOMP_OK || s == GCOMP_ERR_LIMIT) << s;
  const bool pending = s == GCOMP_ERR_LIMIT;
  if (pending) {
    gcomp_buffer_t in = {const_cast<uint8_t *>(&data[first]), 1000, 0};
    uint8_t room[256];
    gcomp_buffer_t o = {room, sizeof(room), 0};
    EXPECT_EQ(gcomp_encoder_update(e, &in, &o), GCOMP_ERR_INVALID_ARG);
    EXPECT_EQ(in.used, 0u);
    EXPECT_EQ(o.used, 0u);
  }

  size_t total = first;
  if (retry) {
    ASSERT_EQ(drain(e, z, &mode), GCOMP_OK);
    ASSERT_EQ(feed(e, &data[first], data.size() - first, z), GCOMP_OK);
    total = data.size();
  }
  ASSERT_EQ(drain(e, z, nullptr), GCOMP_OK);
  gcomp_encoder_destroy(e);

  Bytes back(data.size() + 4096);
  size_t n = 0;
  gcomp_options_t * o = nullptr;
  ASSERT_EQ(gcomp_options_create(&o), GCOMP_OK);
  if (std::strcmp(method, "gzip") == 0 || std::strcmp(method, "zstd") == 0 ||
      std::strcmp(method, "lz4") == 0) {
    const std::string key = std::string(method) + ".concat";
    ASSERT_EQ(gcomp_options_set_bool(o, key.c_str(), 1), GCOMP_OK);
  }
  ASSERT_EQ(gcomp_decode_buffer(reg, method, o, z.data(), z.size(), back.data(),
                back.size(), &n),
      GCOMP_OK);
  gcomp_options_destroy(o);
  ASSERT_EQ(n, total);
  EXPECT_EQ(std::memcmp(back.data(), data.data(), total), 0);
}

TEST(FlushPending, EveryMethodRefusesInputAndStillRoundTrips) {
  gcomp_registry_t * reg = gcomp_registry_default();
  const char * names[64];
  const size_t count = gcomp_registry_names(reg, names, 64);
  ASSERT_GE(count, 20u);
  ASSERT_LE(count, 64u);
  for (size_t i = 0; i < count; i++) {
    for (gcomp_flush_t mode : {GCOMP_FLUSH_SYNC, GCOMP_FLUSH_FULL}) {
      for (bool retry : {false, true}) {
        interrupted(names[i], mode, retry);
        if (::testing::Test::HasFatalFailure()) {
          return;
        }
      }
    }
  }
}

/** The paths with their own flush state: workers, checksums, filter chains. */
TEST(FlushPending, TheThreadedAndChainedPathsToo) {
  struct Case {
    const char * method;
    Configure configure;
  };
  const Case cases[] = {
      {"zstd",
          [](gcomp_options_t * o) {
            gcomp_options_set_uint64(o, "threads.count", 3);
          }},
      {"zstd",
          [](gcomp_options_t * o) {
            gcomp_options_set_bool(o, "zstd.checksum", 1);
          }},
      {"lz4",
          [](gcomp_options_t * o) {
            gcomp_options_set_uint64(o, "threads.count", 3);
          }},
      {"xz",
          [](gcomp_options_t * o) {
            gcomp_options_set_string(o, "xz.filters", "delta:1,delta:4");
          }},
      {"xz",
          [](gcomp_options_t * o) {
            gcomp_options_set_string(o, "xz.filters", "x86");
          }},
      {"xz",
          [](gcomp_options_t * o) {
            gcomp_options_set_uint64(o, "threads.count", 3);
            gcomp_options_set_int64(o, "xz.preset", 1);
            gcomp_options_set_uint64(o, "xz.block_size", 40000);
          }},
  };
  for (const Case & c : cases) {
    for (gcomp_flush_t mode : {GCOMP_FLUSH_SYNC, GCOMP_FLUSH_FULL}) {
      for (bool retry : {false, true}) {
        interrupted(c.method, mode, retry, c.configure);
        if (::testing::Test::HasFatalFailure()) {
          return;
        }
      }
    }
  }
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
