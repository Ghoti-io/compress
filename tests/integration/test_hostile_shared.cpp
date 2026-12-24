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
 * @file test_hostile_shared.cpp
 *
 * The layers every method goes through, given files and calls that once made
 * them hang, allocate what a file asked for, or report success for part of the
 * data.
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/crc32.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/seekable.h>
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
};

Bytes text(size_t n) {
  Bytes v(n);
  for (size_t i = 0; i < n; i++) {
    v[i] = (uint8_t)("hostile input "[i % 14] + (i / 1000) % 3);
  }
  return v;
}

Bytes encode(const char * method, const Bytes & in,
    gcomp_options_t * o = nullptr) {
  Bytes out(in.size() + in.size() / 4 + 4096);
  size_t n = 0;
  EXPECT_EQ(gcomp_encode_buffer(nullptr, method, o, in.data(), in.size(),
                out.data(), out.size(), &n),
      GCOMP_OK)
      << method;
  out.resize(n);
  return out;
}

struct Pipe {
  const Bytes * in;
  size_t at = 0;
  Bytes out;
};

gcomp_status_t pipeRead(void * ctx, uint8_t * buf, size_t cap, size_t * n) {
  Pipe * p = (Pipe *)ctx;
  *n = std::min(cap, p->in->size() - p->at);
  std::memcpy(buf, p->in->data() + p->at, *n);
  p->at += *n;
  return GCOMP_OK;
}

gcomp_status_t pipeWrite(
    void * ctx, const uint8_t * buf, size_t len, size_t * n) {
  Pipe * p = (Pipe *)ctx;
  p->out.insert(p->out.end(), buf, buf + len);
  *n = len;
  return GCOMP_OK;
}

TEST(HostileShared, CallbackDecodingEndsWhenBytesFollowTheStream) {
  const Bytes plain = text(2000);
  for (const char * method : {"deflate", "gzip", "zlib", "lz4", "brotli"}) {
    Bytes in = encode(method, plain);
    in.insert(in.end(), 200000, 0x5A);
    Pipe p;
    p.in = &in;
    EXPECT_EQ(gcomp_decode_stream_cb(
                  nullptr, method, nullptr, pipeRead, &p, pipeWrite, &p),
        GCOMP_OK)
        << method;
    EXPECT_EQ(p.out, plain) << method;
  }
}

/** A frame that states its size, as an indexable file's frames do. */
Bytes sizedFrame(const Bytes & plain) {
  Options o;
  o.u("zstd.content_size", plain.size());
  return encode("zstd", plain, o.o);
}

void put32(Bytes & v, uint32_t x) {
  for (int i = 0; i < 4; i++) {
    v.push_back((uint8_t)(x >> (8 * i)));
  }
}

/** A seek table saying one frame of @p compressed bytes holds @p content. */
void appendTable(Bytes & v, uint32_t compressed, uint32_t content,
    uint32_t frames = 1) {
  put32(v, 0x184D2A5Eu);
  put32(v, frames * 8u + 9u);
  for (uint32_t i = 0; i < frames; i++) {
    put32(v, compressed);
    put32(v, content);
  }
  put32(v, frames);
  v.push_back(0);
  put32(v, 0x8F92EAB1u);
}

gcomp_status_t openSeekable(const Bytes & z, gcomp_options_t * o,
    gcomp_seekable_t ** s) {
  return gcomp_seekable_open_buffer(nullptr, "zstd", o, z.data(), z.size(), s);
}

TEST(HostileShared, AHugeFrameSizeDoesNotWriteAnEmptyFile) {
  const Bytes plain = text(1000);
  Options o;
  o.u("zstd.seekable_frame_size", UINT64_MAX);
  Bytes out(8192);
  size_t n = 0;
  const gcomp_status_t st = gcomp_seekable_write_buffer(nullptr, "zstd", o.o,
      plain.data(), plain.size(), out.data(), out.size(), &n);
  EXPECT_NE(st, GCOMP_OK);
}

TEST(HostileShared, ASeekableFileCutInsideAFrameDoesNotOpen) {
  Bytes z = sizedFrame(text(5000));
  const size_t first = z.size();
  const Bytes second = sizedFrame(text(7000));
  z.insert(z.end(), second.begin(), second.end());
  for (size_t len = 4; len < z.size(); len++) {
    if (len == first) {
      continue; // A whole, shorter stream.
    }
    gcomp_seekable_t * s = nullptr;
    EXPECT_EQ(gcomp_seekable_open_buffer(
                  nullptr, "zstd", nullptr, z.data(), len, &s),
        GCOMP_ERR_CORRUPT)
        << "cut to " << len;
    gcomp_seekable_close(s);
  }
}

TEST(HostileShared, AnEmptySeekTableAfterDataIsCorrupt) {
  Bytes z = sizedFrame(text(100));
  appendTable(z, 0, 0, 0);
  gcomp_seekable_t * s = nullptr;
  EXPECT_EQ(openSeekable(z, nullptr, &s), GCOMP_ERR_CORRUPT);
  gcomp_seekable_close(s);
}

TEST(HostileShared, ASeekTableCannotAskForMoreMemoryThanTheLimit) {
  Bytes z = sizedFrame(text(100));
  appendTable(z, (uint32_t)z.size(), 1u << 30);
  Options o;
  o.u("limits.max_memory_bytes", 1u << 20);
  gcomp_seekable_t * s = nullptr;
  ASSERT_EQ(openSeekable(z, o.o, &s), GCOMP_OK);
  uint8_t byte = 0;
  size_t got = 0;
  EXPECT_EQ(gcomp_seekable_read(s, 0, &byte, 1, &got), GCOMP_ERR_LIMIT);
  gcomp_seekable_close(s);
}

TEST(HostileShared, ASeekTableChecksumIsChecked) {
  const Bytes plain = text(3000);
  Bytes z(8192);
  size_t n = 0;
  ASSERT_EQ(gcomp_seekable_write_buffer(nullptr, "zstd", nullptr, plain.data(),
                plain.size(), z.data(), z.size(), &n),
      GCOMP_OK);
  z.resize(n);
  z[n - 10] ^= 1; // The last byte of the only entry's checksum.
  gcomp_seekable_t * s = nullptr;
  ASSERT_EQ(openSeekable(z, nullptr, &s), GCOMP_OK);
  uint8_t byte = 0;
  size_t got = 0;
  EXPECT_EQ(gcomp_seekable_read(s, 0, &byte, 1, &got), GCOMP_ERR_CORRUPT);
  gcomp_seekable_close(s);
}

gcomp_status_t decodeAlloc(
    const Bytes & z, gcomp_options_t * o, Bytes & out) {
  void * data = nullptr;
  size_t n = 0;
  const gcomp_status_t s =
      gcomp_decode_alloc(nullptr, "zstd", o, z.data(), z.size(), &data, &n);
  out.clear();
  if (s == GCOMP_OK) {
    out.assign((uint8_t *)data, (uint8_t *)data + n);
    gcomp_buffer_free(nullptr, data);
  }
  return s;
}

TEST(HostileShared, DecodeAllocReadsSeveralSizedFrames) {
  const Bytes plain = text(5000);
  Bytes z = sizedFrame(plain);
  const Bytes one = z;
  z.insert(z.end(), one.begin(), one.end());
  Bytes out;
  ASSERT_EQ(decodeAlloc(z, nullptr, out), GCOMP_OK);
  EXPECT_EQ(out.size(), 2 * plain.size());
}

TEST(HostileShared, AnEmptyFirstFrameDoesNotLiftTheRatioLimit) {
  // An empty frame that says so, then a megabyte of zeros in very little.
  Bytes z = {0x28, 0xB5, 0x2F, 0xFD, 0x20, 0x00, 0x01, 0x00, 0x00};
  const Bytes more = encode("zstd", Bytes(1u << 20, 0));
  z.insert(z.end(), more.begin(), more.end());
  Options o;
  o.u("limits.max_expansion_ratio", 10);
  Bytes out;
  EXPECT_EQ(decodeAlloc(z, o.o, out), GCOMP_ERR_LIMIT);
}

uint32_t crcOf(const Bytes & v, size_t at, size_t n) {
  return gcomp_crc32(v.data() + at, n);
}

void set32(Bytes & v, size_t at, uint32_t x) {
  for (int i = 0; i < 4; i++) {
    v[at + i] = (uint8_t)(x >> (8 * i));
  }
}

/** Index padding rounds up to four bytes; four more make the stream invalid. */
TEST(HostileShared, ThreadedXzRefusesAnOverpaddedIndexAsOneThreadDoes) {
  const Bytes plain = text(200000);
  Options enc;
  enc.u("xz.block_size", 50000);
  Bytes z = encode("xz", plain, enc.o);
  // The footer's Backward_Size says where the index starts.
  const size_t foot = z.size() - 12;
  uint32_t stored = 0;
  std::memcpy(&stored, z.data() + foot + 4, 4);
  const size_t index_size = (stored + 1u) * 4u;
  const size_t index = foot - index_size;
  z.insert(z.begin() + (ptrdiff_t)(foot - 4), 4, 0);
  set32(z, index + index_size, crcOf(z, index, index_size));
  set32(z, foot + 4 + 4, stored + 1u);
  set32(z, foot + 4, crcOf(z, foot + 4 + 4, 6));
  for (uint64_t threads : {1u, 4u}) {
    Options o;
    o.u("threads.count", threads);
    Bytes out(plain.size() + 64);
    size_t n = 0;
    EXPECT_EQ(gcomp_decode_buffer(nullptr, "xz", o.o, z.data(), z.size(),
                  out.data(), out.size(), &n),
        GCOMP_ERR_CORRUPT)
        << threads << " threads";
  }
}

/** Under the sanitizers, a job left behind is a leak. */
TEST(HostileShared, DestroyingAThreadedZstdEncoderMidStream) {
  Options o;
  o.u("threads.count", 4);
  gcomp_encoder_t * e = nullptr;
  ASSERT_EQ(gcomp_encoder_create(gcomp_registry_default(), "zstd", o.o, &e),
      GCOMP_OK);
  const Bytes in = text(16u << 20);
  Bytes out(1u << 16);
  gcomp_buffer_t ib = {in.data(), in.size(), 0};
  gcomp_buffer_t ob = {out.data(), out.size(), 0};
  EXPECT_EQ(gcomp_encoder_update(e, &ib, &ob), GCOMP_OK);
  gcomp_encoder_destroy(e);
}

} // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
