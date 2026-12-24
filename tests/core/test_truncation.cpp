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
 * @file test_truncation.cpp
 *
 * A stream of every registered method, cut at every length, is refused by its
 * decoder. Where a format cannot tell that it was cut, the reason is stated
 * here, the case is held to no more than the reason allows, and the method's
 * documentation says the same.
 */

#include <algorithm>
#include <cstdint>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
#include <gtest/gtest.h>
#include <set>
#include <string>
#include <vector>

extern "C" {
#include "core/registry_internal.h"
}

namespace {

using Bytes = std::vector<uint8_t>;

std::vector<std::string> method_names() {
  const char * names[64];
  const size_t n =
      gcomp_registry_names(gcomp_registry_default(), names, 64);
  EXPECT_LE(n, 64u);
  std::vector<std::string> out(names, names + std::min(n, (size_t)64));
  std::sort(out.begin(), out.end());
  return out;
}

// Text with repeats, a run and some noise, so that a stream has literals,
// matches and, for rle, both kinds of packet.
Bytes sample(size_t n, uint32_t seed) {
  Bytes d;
  uint32_t x = seed;
  while (d.size() < n) {
    x = x * 1103515245u + 12345u;
    const unsigned kind = (x >> 24) % 4;
    const unsigned len = 1 + (x >> 8) % 40;
    for (unsigned i = 0; i < len && d.size() < n; i++) {
      if (kind == 0) {
        d.push_back((uint8_t)("the quick brown fox "[i % 20]));
      }
      else if (kind == 1) {
        d.push_back((uint8_t)(x >> 16));
      }
      else {
        x = x * 1103515245u + 12345u;
        d.push_back((uint8_t)(x >> 24));
      }
    }
  }
  return d;
}

struct Option {
  std::string key;
  const char * str;
  uint64_t num;
  char type; // 's'tring, 'u'int64, 'i'nt64, 'b'ool
};

gcomp_options_t * make_options(const std::vector<Option> & list) {
  gcomp_options_t * o = nullptr;
  EXPECT_EQ(gcomp_options_create(&o), GCOMP_OK);
  for (const Option & k : list) {
    switch (k.type) {
    case 's':
      EXPECT_EQ(gcomp_options_set_string(o, k.key.c_str(), k.str), GCOMP_OK);
      break;
    case 'u':
      EXPECT_EQ(gcomp_options_set_uint64(o, k.key.c_str(), k.num), GCOMP_OK);
      break;
    case 'i':
      EXPECT_EQ(gcomp_options_set_int64(o, k.key.c_str(), (int64_t)k.num), GCOMP_OK);
      break;
    default:
      EXPECT_EQ(gcomp_options_set_bool(o, k.key.c_str(), k.num != 0), GCOMP_OK);
    }
  }
  return o;
}

Bytes encode(const std::string & method, gcomp_options_t * options,
    const Bytes & data) {
  Bytes out(data.size() * 3 + 70000);
  size_t n = 0;
  EXPECT_EQ(gcomp_encode_buffer(gcomp_registry_default(), method.c_str(),
                options, data.data(), data.size(), out.data(), out.size(), &n),
      GCOMP_OK)
      << method;
  out.resize(n);
  return out;
}

struct Decoded {
  gcomp_status_t status;
  Bytes out;
};

Decoded decode(const std::string & method, gcomp_options_t * options,
    const uint8_t * z, size_t n, size_t cap) {
  Decoded r = {GCOMP_OK, Bytes(cap)};
  gcomp_decoder_t * d = nullptr;
  r.status = gcomp_decoder_create(
      gcomp_registry_default(), method.c_str(), options, &d);
  if (r.status != GCOMP_OK) {
    return r;
  }
  gcomp_buffer_t in = {(void *)z, n, 0};
  gcomp_buffer_t ob = {r.out.data(), r.out.size(), 0};
  r.status = gcomp_decoder_update(d, &in, &ob);
  if (r.status == GCOMP_OK) {
    r.status = gcomp_decoder_finish(d, &ob);
  }
  r.out.resize(ob.used);
  gcomp_decoder_destroy(d);
  return r;
}

// Why an accepted prefix is not a fault.
enum class Excuse {
  None,      // every cut is an error
  NoFraming, // a filter: any bytes are a whole stream
  Packets,   // rle: a cut between two packets leaves a whole stream
  NoEnd      // no end marker and no size given: see the method's documentation
};

struct Case {
  std::string method;
  std::string name;
  std::vector<Option> encode;
  std::vector<Option> decode;
  Excuse excuse;
  bool sized; // the decoder is given `<method>.uncompressed_size`
};

// The offsets at which an rle stream may be cut and still be whole.
std::set<size_t> rle_boundaries(const Bytes & z, bool tga) {
  std::set<size_t> at = {0};
  size_t i = 0;
  while (i < z.size()) {
    const uint8_t c = z[i];
    if (tga) {
      i += 1 + ((c & 0x80) ? 1 : (size_t)(c + 1));
    }
    else if (c < 128) {
      i += 2 + (size_t)c;
    }
    else if (c > 128) {
      i += 2;
    }
    else {
      i += 1;
    }
    at.insert(i);
  }
  return at;
}

std::vector<Case> cases_for(const std::string & m) {
  const Excuse none = Excuse::None;
  if (m == "delta" || m == "bcj") {
    std::vector<Option> o;
    if (m == "bcj") {
      o = {{"bcj.arch", "x86", 0, 's'}};
    }
    return {{m, "", o, o, Excuse::NoFraming, false}};
  }
  if (m == "rle") {
    return {{m, "packbits", {}, {}, Excuse::Packets, false},
        {m, "tga", {{"rle.format", "tga", 0, 's'}},
            {{"rle.format", "tga", 0, 's'}}, Excuse::Packets, false}};
  }
  if (m == "shrink" || m == "reduce") {
    return {{m, "no size", {}, {}, Excuse::NoEnd, false},
        {m, "sized", {}, {}, none, true}};
  }
  if (m == "implode") {
    const std::vector<Option> small = {
        {"implode.dictionary_size", nullptr, 4096, 'u'},
        {"implode.literal_tree", nullptr, 0, 'b'}};
    return {{m, "no size", {}, {}, Excuse::NoEnd, false},
        {m, "sized", {}, {}, none, true},
        {m, "no literal tree", small, small, Excuse::NoEnd, false},
        {m, "no literal tree, sized", small, small, none, true}};
  }
  std::vector<Case> out = {{m, "", {}, {}, none, false}};
  if (m == "lzw") {
    const std::vector<Option> tiff = {{"lzw.format", "tiff", 0, 's'}};
    out.push_back({m, "tiff", tiff, tiff, none, false});
  }
  if (m == "lz4" || m == "zstd") {
    const char * key = m == "lz4" ? "lz4.content_checksum" : "zstd.checksum";
    const std::vector<Option> off = {{key, nullptr, 0, 'b'}};
    out.push_back({m, "no checksum", off, {}, none, false});
  }
  if (m == "deflate" || m == "deflate64" || m == "gzip" || m == "zlib") {
    const char * key = m == "deflate64" ? "deflate64.level" : "deflate.level";
    const std::vector<Option> stored = {{key, nullptr, 0, 'i'}};
    out.push_back({m, "stored", stored, {}, none, false});
  }
  if (m == "brotli") {
    out.push_back({m, "stored", {{"brotli.level", nullptr, 0, 'i'}}, {}, none,
        false});
  }
  if (m == "xz") {
    out.push_back({m, "blocks", {{"xz.block_size", nullptr, 300, 'u'}}, {},
        none, false});
  }
  return out;
}

void run(const Case & c, size_t size) {
  SCOPED_TRACE(c.method + " " + c.name + ", " + std::to_string(size));
  const Bytes data = sample(size, 99);
  gcomp_options_t * eo = make_options(c.encode);
  const Bytes z = encode(c.method, eo, data);
  gcomp_options_destroy(eo);
  std::vector<Option> dopts = c.decode;
  const std::string key = c.method + ".uncompressed_size";
  if (c.sized) {
    dopts.push_back({key, nullptr, size, 'u'});
  }
  gcomp_options_t * dopt = make_options(dopts);

  const size_t cap = data.size() + 4096;
  const Decoded whole = decode(c.method, dopt, z.data(), z.size(), cap);
  ASSERT_EQ(whole.status, GCOMP_OK);
  if (c.excuse != Excuse::NoEnd) {
    ASSERT_EQ(whole.out, data);
  }

  std::set<size_t> boundaries;
  if (c.excuse == Excuse::Packets) {
    boundaries = rle_boundaries(z, c.name == "tga");
  }
  size_t accepted = 0;
  std::string first;
  for (size_t n = 0; n < z.size(); n++) {
    const Decoded r = decode(c.method, dopt, z.data(), n, cap);
    if (r.status != GCOMP_OK) {
      continue;
    }
    bool excused = false;
    switch (c.excuse) {
    case Excuse::None:
      // Cutting only what nothing is read from loses nothing: with a size
      // given, the last bits may be padding the decoder never needs.
      excused = c.sized && r.out == data;
      break;
    case Excuse::NoFraming:
      excused = true;
      break;
    case Excuse::Packets:
      excused = boundaries.count(n) != 0;
      break;
    case Excuse::NoEnd:
      // What was decoded is the start of the data, give or take the two bytes
      // that padding can read as.
      excused = r.out.size() <= data.size() &&
          std::equal(r.out.begin(),
              r.out.begin() + (r.out.size() > 3 ? r.out.size() - 3 : 0),
              data.begin());
      // And for reduce and implode, what is accepted ended within the padding
      // of its last byte: that byte completed something, so there is more
      // output than there was without it. (shrink's controls emit nothing.)
      if (excused && c.method != "shrink" && n > 0 && !r.out.empty()) {
        const Decoded less = decode(c.method, dopt, z.data(), n - 1, cap);
        excused = less.out.size() < r.out.size();
      }
      break;
    }
    if (!excused) {
      if (accepted++ == 0) {
        first = "first at " + std::to_string(n) + " of " +
            std::to_string(z.size()) + ", " + std::to_string(r.out.size()) +
            " bytes out";
      }
    }
  }
  EXPECT_EQ(accepted, 0u) << first;
  gcomp_options_destroy(dopt);
}

} // namespace

TEST(Truncation, EveryDecoderRefusesAStreamCutShort) {
  const std::vector<std::string> names = method_names();
  ASSERT_GE(names.size(), 20u);
  for (const std::string & method : names) {
    for (const Case & c : cases_for(method)) {
      for (size_t size : {size_t(0), size_t(1), size_t(9), size_t(1500)}) {
        run(c, size);
      }
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
