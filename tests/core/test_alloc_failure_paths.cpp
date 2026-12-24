/**
 * @file
 *
 * Allocation failure on the paths test_alloc_failure.cpp does not take: worker
 * threads, the callback and allocating entry points, and seekable files.  The
 * rule is the same one: GCOMP_OK with the right bytes, or GCOMP_ERR_MEMORY,
 * and nothing left allocated.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "failing_allocator.h"

#include <ghoti.io/compress/bzip2.h>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/lz4.h>
#include <ghoti.io/compress/lzma.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/seekable.h>
#include <ghoti.io/compress/stream.h>
#include <ghoti.io/compress/xz.h>
#include <ghoti.io/compress/zstd.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

Bytes text(size_t n) {
  static const char * words[] = {
      "alpha ", "bravo ", "charlie ", "delta ", "echo ", "foxtrot\n"};
  Bytes v;
  uint32_t x = 2463534242u;
  while (v.size() < n) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    const char * w = words[x % 6];
    v.insert(v.end(), w, w + std::strlen(w));
  }
  v.resize(n);
  return v;
}

/// One run of a path: its status, and whether what came out was right.
struct Outcome {
  gcomp_status_t status;
  bool right;
};

using Path = std::function<Outcome(gcomp_registry_t *, gcomp_options_t *)>;
using Configure = std::function<void(gcomp_options_t *)>;

Outcome run(gcomp_allocator_t * a, const Configure & setup, const Path & path) {
  gcomp_registry_t * reg = nullptr;
  gcomp_status_t s = gcomp_registry_create(a, &reg);
  if (s != GCOMP_OK) {
    return {s, false};
  }
  Outcome o = {GCOMP_OK, false};
  o.status = gcomp_method_zstd_register(reg);
  if (o.status == GCOMP_OK) {
    o.status = gcomp_method_lz4_register(reg);
  }
  if (o.status == GCOMP_OK) {
    o.status = gcomp_method_lzma2_register(reg); // xz is built on it.
  }
  if (o.status == GCOMP_OK) {
    o.status = gcomp_method_xz_register(reg);
  }
  if (o.status == GCOMP_OK) {
    o.status = gcomp_method_bzip2_register(reg);
  }
  gcomp_options_t * opts = nullptr;
  if (o.status == GCOMP_OK) {
    o.status = gcomp_options_create_with_allocator(a, &opts);
  }
  if (o.status == GCOMP_OK) {
    if (setup) {
      // A setter that cannot allocate leaves the option at its default, which
      // is a different run and still has to be a correct one.
      setup(opts);
    }
    o = path(reg, opts);
  }
  gcomp_options_destroy(opts);
  gcomp_registry_destroy(reg);
  return o;
}

/**
 * Fail each allocation of a path in turn.  With worker threads the k-th
 * allocation is not the same one from run to run, so the number made is taken
 * as a guide and a run that never reaches k is not a failure.
 */
void sweep(const Configure & setup, const Path & path) {
  FailingAllocator counter;
  const Outcome base = run(counter.allocator(), setup, path);
  ASSERT_EQ(base.status, GCOMP_OK);
  ASSERT_TRUE(base.right);
  ASSERT_EQ(counter.live_blocks(), 0u);
  const size_t n = counter.calls();
  ASSERT_GT(n, 0u);
  const size_t step = n > 160 ? n / 160 + 1 : 1;
  for (size_t k = 1; k <= n; k += step) {
    FailingAllocator fa;
    fa.fail_at(k);
    const Outcome o = run(fa.allocator(), setup, path);
    EXPECT_TRUE(o.status == GCOMP_OK || o.status == GCOMP_ERR_MEMORY)
        << "allocation " << k << " of " << n << " gave "
        << gcomp_status_to_string(o.status);
    if (o.status == GCOMP_OK) {
      EXPECT_TRUE(o.right) << "allocation " << k << " of " << n;
    }
    EXPECT_EQ(fa.live_blocks(), 0u) << "allocation " << k << " of " << n;
    if (::testing::Test::HasFailure()) {
      return;
    }
  }
}

Path round_trip(const char * method, const Bytes & data) {
  return [method, &data](gcomp_registry_t * r, gcomp_options_t * o) {
    void * z = nullptr;
    void * back = nullptr;
    size_t zn = 0, n = 0;
    Outcome out = {GCOMP_OK, false};
    out.status =
        gcomp_encode_alloc(r, method, o, data.data(), data.size(), &z, &zn);
    if (out.status == GCOMP_OK) {
      out.status = gcomp_decode_alloc(r, method, o, z, zn, &back, &n);
    }
    if (out.status == GCOMP_OK) {
      out.right = n == data.size() && std::memcmp(back, data.data(), n) == 0;
    }
    gcomp_buffer_free(r, z);
    gcomp_buffer_free(r, back);
    return out;
  };
}

struct Stream {
  const Bytes * in;
  size_t at = 0;
  Bytes out;
};

gcomp_status_t read_cb(void * ctx, uint8_t * buf, size_t len, size_t * got) {
  Stream * s = static_cast<Stream *>(ctx);
  const size_t n = std::min(len, s->in->size() - s->at);
  std::memcpy(buf, s->in->data() + s->at, n);
  s->at += n;
  *got = n;
  return GCOMP_OK;
}

gcomp_status_t write_cb(
    void * ctx, const uint8_t * buf, size_t len, size_t * put) {
  Stream * s = static_cast<Stream *>(ctx);
  s->out.insert(s->out.end(), buf, buf + len);
  *put = len;
  return GCOMP_OK;
}

Path callbacks(const char * method, const Bytes & data) {
  return [method, &data](gcomp_registry_t * r, gcomp_options_t * o) {
    Stream e;
    e.in = &data;
    Outcome out = {GCOMP_OK, false};
    out.status =
        gcomp_encode_stream_cb(r, method, o, read_cb, &e, write_cb, &e);
    if (out.status != GCOMP_OK) {
      return out;
    }
    Stream d;
    d.in = &e.out;
    out.status =
        gcomp_decode_stream_cb(r, method, o, read_cb, &d, write_cb, &d);
    out.right = d.out == data;
    return out;
  };
}

gcomp_status_t seek_cb(
    void * ctx, uint64_t offset, void * dst, size_t len, size_t * got) {
  const Bytes * z = static_cast<const Bytes *>(ctx);
  const size_t n =
      offset >= z->size() ? 0 : std::min(len, z->size() - (size_t)offset);
  std::memcpy(dst, z->data() + (size_t)offset, n);
  *got = n;
  return GCOMP_OK;
}

/// Write a seekable file (or a plain concatenation) and read a span of it.
Path seekable(const Bytes & data, bool table) {
  return [&data, table](gcomp_registry_t * r, gcomp_options_t * o) {
    // Without a table, each frame has to declare its size.
    const size_t half = data.size() / 2;
    Outcome out = {GCOMP_OK, false};
    Bytes z(data.size() * 2 + 4096);
    size_t zn = 0;
    if (table) {
      out.status = gcomp_seekable_write_buffer(
          r, "zstd", o, data.data(), data.size(), z.data(), z.size(), &zn);
    }
    else {
      size_t a = 0, b = 0;
      out.status = gcomp_options_set_uint64(o, "zstd.content_size", half);
      if (out.status == GCOMP_OK) {
        out.status = gcomp_encode_buffer(
            r, "zstd", o, data.data(), half, z.data(), z.size(), &a);
      }
      if (out.status == GCOMP_OK) {
        out.status = gcomp_encode_buffer(r, "zstd", o, data.data() + half,
            data.size() - half, z.data() + a, z.size() - a, &b);
      }
      zn = a + b;
    }
    if (out.status != GCOMP_OK) {
      return out;
    }
    z.resize(zn);
    const size_t from = data.size() / 3, len = data.size() / 3;
    for (int by_callback = 0; by_callback < 2; by_callback++) {
      gcomp_seekable_t * s = nullptr;
      out.status = by_callback
          ? gcomp_seekable_open_cb(
                r, "zstd", o, seek_cb, &z, (uint64_t)z.size(), &s)
          : gcomp_seekable_open_buffer(r, "zstd", o, z.data(), z.size(), &s);
      if (out.status != GCOMP_OK) {
        return out;
      }
      Bytes got(len);
      size_t n = 0;
      out.status = gcomp_seekable_read(s, from, got.data(), len, &n);
      out.right = n == len && std::memcmp(got.data(), &data[from], len) == 0;
      gcomp_seekable_close(s);
      if (out.status != GCOMP_OK || !out.right) {
        return out;
      }
    }
    return out;
  };
}

Configure ints(std::vector<std::pair<const char *, int64_t>> i64,
    std::vector<std::pair<const char *, uint64_t>> u64) {
  return [i64, u64](gcomp_options_t * o) {
    for (auto & p : i64) {
      gcomp_options_set_int64(o, p.first, p.second);
    }
    for (auto & p : u64) {
      gcomp_options_set_uint64(o, p.first, p.second);
    }
  };
}

TEST(AllocFailurePaths, ZstdThreads) {
  const Bytes d = text(900000);
  const Configure s = ints(
      {{"zstd.level", 1}}, {{"threads.count", 3}, {"zstd.job_size", 131072}});
  sweep(s, round_trip("zstd", d));
}

TEST(AllocFailurePaths, ZstdThreadsLongDistanceAndDictionary) {
  const Bytes d = text(900000);
  const Bytes dict = text(4096);
  sweep(
      [&dict](gcomp_options_t * o) {
        gcomp_options_set_int64(o, "zstd.level", 1);
        gcomp_options_set_uint64(o, "threads.count", 3);
        gcomp_options_set_bool(o, "zstd.long", 1);
        gcomp_options_set_bytes(o, "zstd.dictionary", dict.data(), dict.size());
      },
      round_trip("zstd", d));
}

TEST(AllocFailurePaths, Lz4Threads) {
  const Bytes d = text(900000);
  sweep(ints({}, {{"threads.count", 3}}), round_trip("lz4", d));
}

TEST(AllocFailurePaths, XzThreads) {
  const Bytes d = text(200000);
  sweep(ints({{"xz.preset", 0}},
            {{"threads.count", 3}, {"xz.block_size", 40000}}),
      round_trip("xz", d));
}

TEST(AllocFailurePaths, Bzip2Threads) {
  const Bytes d = text(350000);
  sweep(ints({{"bzip2.level", 1}}, {{"threads.count", 3}}),
      round_trip("bzip2", d));
}

TEST(AllocFailurePaths, StreamCallbacks) {
  const Bytes d = text(150000);
  sweep(nullptr, callbacks("zstd", d));
  sweep(nullptr, callbacks("lz4", d));
}

TEST(AllocFailurePaths, ThreadedStreamCallbacks) {
  const Bytes d = text(400000);
  sweep(ints({{"xz.preset", 0}},
            {{"threads.count", 3}, {"xz.block_size", 80000}}),
      callbacks("xz", d));
}

TEST(AllocFailurePaths, Seekable) {
  const Bytes d = text(120000);
  sweep(nullptr, seekable(d, true));
  sweep(nullptr, seekable(d, false));
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
