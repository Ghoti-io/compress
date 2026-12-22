/**
 * @file test_ppmd.cpp
 *
 * The ppmd7 and ppmd8 methods: streams 7-Zip 25.01 wrote, which the encoder has
 * to reproduce and the decoder to read; every way of cutting the buffers;
 * arenas small enough to fill in a few hundred bytes; malformed streams; and
 * the limits.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "../legacy_zip_helpers.h"
#include <ghoti.io/compress/crc32.h>
#include <ghoti.io/compress/ppmd.h>

namespace {

constexpr uint64_t kUnknown = UINT64_MAX;

auto cfg(const std::string & m, uint64_t order, uint64_t memory,
    bool cut_off = false, bool end_mark = true) {
  return [=](gcomp_options_t * o) {
    EXPECT_EQ(gcomp_options_set_uint64(o, (m + ".order").c_str(), order), GCOMP_OK);
    EXPECT_EQ(gcomp_options_set_uint64(o, (m + ".memory_size").c_str(), memory),
        GCOMP_OK);
    if (m == "ppmd8") {
      gcomp_options_set_bool(o, "ppmd8.cut_off", cut_off);
    }
    else {
      gcomp_options_set_bool(o, "ppmd7.end_mark", end_mark);
    }
  };
}

/// What 7z gives a decoder of its streams: the size, there being no end mark.
auto sized(uint64_t order, uint64_t memory, uint64_t size) {
  return [=](gcomp_options_t * o) {
    cfg("ppmd7", order, memory)(o);
    gcomp_options_set_uint64(o, "ppmd7.uncompressed_size", size);
  };
}

template <class F>
Bytes encode(const char * method, const Bytes & in, F set) {
  gcomp_options_t * o = nullptr;
  gcomp_options_create(&o);
  set(o);
  void * p = nullptr;
  size_t n = 0;
  EXPECT_EQ(gcomp_encode_alloc(nullptr, method, o, in.data(), in.size(), &p, &n),
      GCOMP_OK);
  gcomp_options_destroy(o);
  Bytes out((uint8_t *)p, (uint8_t *)p + n);
  gcomp_buffer_free(nullptr, p);
  return out;
}

/// Encode a few bytes at a time into a few bytes of room.
template <class F>
Bytes encode_steps(const char * method, const Bytes & in, size_t in_step,
    size_t out_step, F set) {
  gcomp_options_t * o = nullptr;
  gcomp_options_create(&o);
  set(o);
  gcomp_encoder_t * e = nullptr;
  EXPECT_EQ(
      gcomp_encoder_create(gcomp_registry_default(), method, o, &e), GCOMP_OK);
  gcomp_options_destroy(o);
  Bytes out, room(out_step);
  size_t pos = 0;
  while (pos < in.size()) {
    gcomp_buffer_t ib = {in.data() + pos, std::min(in_step, in.size() - pos), 0};
    gcomp_buffer_t ob = {room.data(), room.size(), 0};
    EXPECT_EQ(gcomp_encoder_update(e, &ib, &ob), GCOMP_OK);
    pos += ib.used;
    out.insert(out.end(), room.data(), room.data() + ob.used);
  }
  gcomp_status_t s;
  do {
    gcomp_buffer_t ob = {room.data(), room.size(), 0};
    s = gcomp_encoder_finish(e, &ob);
    out.insert(out.end(), room.data(), room.data() + ob.used);
  } while (s == GCOMP_ERR_LIMIT);
  EXPECT_EQ(s, GCOMP_OK);
  gcomp_encoder_destroy(e);
  return out;
}

/// Runs copied from earlier, broken up by noise: contexts at every order, and
/// enough of them to fill an arena.
Bytes mix(size_t n) {
  Bytes o;
  g_seed = 99;
  while (o.size() < n) {
    const size_t k = 1 + next_rand() % 40;
    if (o.size() > 300 && next_rand() % 10 < 7) {
      const uint32_t hi = next_rand();
      const size_t p = (hi << 16 | next_rand()) % (o.size() - k);
      for (size_t i = 0; i < k; i++) {
        o.push_back(o[p + i]);
      }
    }
    else {
      for (size_t i = 0; i < k; i++) {
        o.push_back((uint8_t)next_rand());
      }
    }
  }
  o.resize(n);
  return o;
}

struct Golden {
  const char * method;
  bool words;
  size_t size;
  unsigned order;
  uint32_t memory;
  bool cut_off;
  size_t coded;
  uint32_t crc;
};

/// The size and CRC-32 of the stream 7-Zip 25.01 makes of each input.
const Golden kGolden[] = {
    {"ppmd7", true, 50000, 6, 1048576, false, 4464, 0x4bdfc408u},
    {"ppmd7", false, 400000, 2, 65536, false, 370608, 0xad8995e9u},
    {"ppmd7", false, 400000, 8, 65536, false, 379108, 0xc985d7c5u},
    {"ppmd7", false, 900000, 32, 1048576, false, 747597, 0x4d63e47eu},
    {"ppmd7", false, 300000, 5, 100004, false, 266752, 0x97793938u},
    {"ppmd8", true, 50000, 8, 1048576, false, 4547, 0xbd297c23u},
    {"ppmd8", false, 900000, 6, 1048576, false, 717623, 0xd96caa6eu},
    {"ppmd8", false, 900000, 6, 1048576, true, 686367, 0x57a2efcbu},
    {"ppmd8", false, 900000, 10, 1048576, true, 703189, 0x0d3371a1u},
    {"ppmd8", false, 900000, 16, 1048576, true, 710621, 0xf3770a6fu},
};

}  // namespace

TEST(Ppmd, SameBytesAs7Zip) {
  for (const Golden & g : kGolden) {
    SCOPED_TRACE(std::string(g.method) + " order " + std::to_string(g.order) +
        " memory " + std::to_string(g.memory) + (g.cut_off ? " cut" : ""));
    const Bytes in = g.words ? words(g.size) : mix(g.size);
    const auto set = cfg(g.method, g.order, g.memory, g.cut_off, false);
    const Bytes coded = encode(g.method, in, set);
    ASSERT_EQ(coded.size(), g.coded);
    ASSERT_EQ(gcomp_crc32(coded.data(), coded.size()) ^ 0xFFFFFFFFu, g.crc);
    Bytes back;
    if (std::string(g.method) == "ppmd7") {
      ASSERT_EQ(decode_with(g.method, coded, back,
                    sized(g.order, g.memory, in.size())),
          GCOMP_OK);
    }
    else {
      ASSERT_EQ(decode_with(g.method, coded, back, set), GCOMP_OK);
    }
    EXPECT_TRUE(back == in);
  }
}

TEST(Ppmd, ShortStreamsFrom7Zip) {
  const std::string s = "abracadabra abracadabra abracadabra abracadabra ";
  const Bytes in(s.begin(), s.end());
  const Bytes h = from_hex("0061037c3b105fee1033f6d0cf0000");
  const Bytes i = from_hex("61037c120ce513ae56237fcf3af2dc00");
  EXPECT_EQ(encode("ppmd7", in, cfg("ppmd7", 6, 1 << 20, false, false)), h);
  EXPECT_EQ(encode("ppmd8", in, cfg("ppmd8", 8, 1 << 20)), i);
  Bytes back;
  ASSERT_EQ(decode_with("ppmd7", h, back, sized(6, 1 << 20, in.size())), GCOMP_OK);
  EXPECT_EQ(back, in);
  ASSERT_EQ(decode_with("ppmd8", i, back, cfg("ppmd8", 8, 1 << 20)), GCOMP_OK);
  EXPECT_EQ(back, in);
}

TEST(Ppmd, Empty) {
  Bytes back;
  // 7-Zip accepts exactly these bytes for an empty ZIP member.
  const Bytes i = encode("ppmd8", {}, cfg("ppmd8", 8, 1 << 20));
  EXPECT_EQ(i, from_hex("ff00ff0000"));
  EXPECT_EQ(decode_with("ppmd8", i, back, cfg("ppmd8", 8, 1 << 20)), GCOMP_OK);
  EXPECT_TRUE(back.empty());
  const Bytes h = encode("ppmd7", {}, cfg("ppmd7", 8, 1 << 20));
  EXPECT_EQ(decode_with("ppmd7", h, back, cfg("ppmd7", 8, 1 << 20)), GCOMP_OK);
  EXPECT_TRUE(back.empty());
  const Bytes z = encode("ppmd7", {}, cfg("ppmd7", 8, 1 << 20, false, false));
  EXPECT_EQ(z, Bytes(5, 0));
  EXPECT_EQ(decode_with("ppmd7", z, back, sized(8, 1 << 20, 0)), GCOMP_OK);
}

TEST(Ppmd, EveryBuffering) {
  const Bytes in = mix(20000);
  for (const char * m : {"ppmd7", "ppmd8"}) {
    const auto set = cfg(m, 7, 30000, true);
    const Bytes coded = encode(m, in, set);
    for (size_t in_step : {1u, 2u, 3u, 7u, 100u, 100000u}) {
      for (size_t out_step : {1u, 5u, 4096u}) {
        SCOPED_TRACE(std::string(m) + " " + std::to_string(in_step) + "/" +
            std::to_string(out_step));
        EXPECT_TRUE(encode_steps(m, in, in_step, out_step, set) == coded);
        Bytes back;
        EXPECT_EQ(decode_steps(m, coded, back, in_step, out_step, set), GCOMP_OK);
        EXPECT_TRUE(back == in);
      }
    }
  }
}

// Arenas that fill every few hundred bytes, at sizes that leave the units
// unaligned to the block's start, and at the least there is: there, cutting the
// model back can never free the quarter it wants to, and it must still end.
TEST(Ppmd, SmallArenas) {
  Bytes in = mix(12000);
  const Bytes w = words(8000);
  in.insert(in.end(), w.begin(), w.end());
  in.insert(in.end(), 3000, 0x20);
  for (const char * m : {"ppmd7", "ppmd8"}) {
    for (uint64_t memory : {2048u, 2049u, 2050u, 2051u, 2200u, 4000u, 9001u, 40000u}) {
      for (uint64_t order : {2u, 3u, 9u, 10u, 16u, 64u}) {
        for (bool cut : {false, true}) {
          if (m[4] == '8' ? order > 16 : cut) {
            continue;
          }
          SCOPED_TRACE(std::string(m) + " " + std::to_string(memory) + " " +
              std::to_string(order) + (cut ? " cut" : ""));
          const auto set = cfg(m, order, memory, cut);
          Bytes back;
          ASSERT_EQ(decode_with(m, encode(m, in, set), back, set), GCOMP_OK);
          ASSERT_TRUE(back == in);
        }
      }
    }
  }
}

TEST(Ppmd, StopsAtTheEndOfItsStream) {
  const Bytes in = words(3000);
  for (const char * m : {"ppmd7", "ppmd8"}) {
    const auto set = cfg(m, 6, 1 << 16);
    Bytes coded = encode(m, in, set);
    const size_t n = coded.size();
    coded.resize(n + 50, 0x55);
    gcomp_options_t * o = nullptr;
    gcomp_options_create(&o);
    set(o);
    gcomp_decoder_t * d = nullptr;
    ASSERT_EQ(gcomp_decoder_create(gcomp_registry_default(), m, o, &d), GCOMP_OK);
    gcomp_options_destroy(o);
    Bytes out(in.size() + 100);
    gcomp_buffer_t ib = {coded.data(), coded.size(), 0};
    gcomp_buffer_t ob = {out.data(), out.size(), 0};
    ASSERT_EQ(gcomp_decoder_update(d, &ib, &ob), GCOMP_OK);
    EXPECT_EQ(ib.used, n) << m;
    EXPECT_EQ(ob.used, in.size()) << m;
    gcomp_decoder_destroy(d);
  }
}

TEST(Ppmd, Malformed) {
  const Bytes in = words(2000);
  Bytes back;
  for (const char * m : {"ppmd7", "ppmd8"}) {
    const auto set = cfg(m, 6, 1 << 16);
    const Bytes coded = encode(m, in, set);
    for (size_t n = 0; n < coded.size(); n++) {
      const Bytes cut(coded.begin(), coded.begin() + (long)n);
      ASSERT_EQ(decode_with(m, cut, back, set), GCOMP_ERR_CORRUPT) << m << n;
    }
    Bytes bad = coded;
    bad.back() ^= 1;
    EXPECT_EQ(decode_with(m, bad, back, set), GCOMP_ERR_CORRUPT) << m;
    // Any other change is either noticed or decodes to something else, and
    // never runs on without end.
    for (size_t i = 0; i < coded.size(); i++) {
      bad = coded;
      bad[i] ^= 0x40;
      const gcomp_status_t s = decode_with(m, bad, back, set, 1u << 20);
      ASSERT_TRUE(s != GCOMP_OK || back != in) << m << i;
    }
  }
  // 7z's: the first byte is always 0, all ones is no code, a size that is not
  // the data's is an error either way, and so is an end mark. (A size wrong by
  // a symbol or two can go unseen: a well predicted one costs no whole byte.)
  const Bytes h = encode("ppmd7", in, cfg("ppmd7", 6, 1 << 16, false, false));
  const Bytes marked = encode("ppmd7", in, cfg("ppmd7", 6, 1 << 16));
  Bytes bad = h;
  bad[0] = 1;
  EXPECT_EQ(decode_with("ppmd7", bad, back, sized(6, 1 << 16, 2000)), GCOMP_ERR_CORRUPT);
  bad = h;
  std::fill(bad.begin() + 1, bad.begin() + 5, 0xFF);
  EXPECT_EQ(decode_with("ppmd7", bad, back, sized(6, 1 << 16, 2000)), GCOMP_ERR_CORRUPT);
  EXPECT_EQ(decode_with("ppmd7", h, back, sized(6, 1 << 16, 2000)), GCOMP_OK);
  EXPECT_EQ(decode_with("ppmd7", h, back, sized(6, 1 << 16, 1900)), GCOMP_ERR_CORRUPT);
  EXPECT_EQ(decode_with("ppmd7", h, back, sized(6, 1 << 16, 2100)), GCOMP_ERR_CORRUPT);
  EXPECT_EQ(decode_with("ppmd7", marked, back, sized(6, 1 << 16, 2000)), GCOMP_ERR_CORRUPT);
  EXPECT_EQ(decode_with("ppmd7", marked, back, sized(6, 1 << 16, 2001)), GCOMP_ERR_CORRUPT);
  EXPECT_EQ(decode_with("ppmd7", marked, back, sized(6, 1 << 16, kUnknown)), GCOMP_OK);
}

// Any bytes at all drive the same model a good stream does.
TEST(Ppmd, NoiseIsHarmless) {
  Bytes back;
  for (uint32_t seed = 1; seed <= 300; seed++) {
    Bytes in = noise(3000, seed);
    in[0] = 0;
    for (const char * m : {"ppmd7", "ppmd8"}) {
      (void)decode_with(m, in, back,
          cfg(m, 2 + seed % 15, 2048 + 97 * (seed % 50), seed & 1), 1u << 18);
    }
  }
}

TEST(Ppmd, OptionsAndLimits) {
  const Bytes in = words(5000);
  Bytes back;
  for (const char * m : {"ppmd7", "ppmd8"}) {
    const uint64_t top = m[4] == '7' ? 64 : 16;
    const std::string name = m;
    gcomp_options_t * o = nullptr;
    gcomp_options_create(&o);
    for (uint64_t order : {(uint64_t)1, top + 1}) {
      gcomp_encoder_t * e = nullptr;
      gcomp_options_set_uint64(o, (name + ".order").c_str(), order);
      EXPECT_NE(gcomp_encoder_create(gcomp_registry_default(), m, o, &e), GCOMP_OK);
      gcomp_encoder_destroy(e);
    }
    gcomp_options_destroy(o);
    const auto set = cfg(m, 6, 1 << 20);
    const Bytes coded = encode(m, in, set);
    const auto with = [&](const char * key, uint64_t v) {
      return [=](gcomp_options_t * p) {
        set(p);
        gcomp_options_set_uint64(p, key, v);
      };
    };
    EXPECT_EQ(decode_with(m, coded, back, with("limits.max_memory_bytes", (1 << 20) - 1)), GCOMP_ERR_LIMIT);
    EXPECT_EQ(decode_with(m, coded, back, with("limits.max_memory_bytes", 1 << 20)), GCOMP_OK);
    EXPECT_EQ(decode_with(m, coded, back, with("limits.max_output_bytes", 4999)), GCOMP_ERR_LIMIT);
    EXPECT_EQ(decode_with(m, coded, back, with("limits.max_output_bytes", 5000)), GCOMP_OK);
    EXPECT_EQ(decode_with(m, coded, back, with("limits.max_expansion_ratio", 2)), GCOMP_ERR_LIMIT);
    // The most a stream expands stays under the default ratio, and near it.
    const Bytes zeros(3000000, 0);
    const Bytes z = encode(m, zeros, set);
    EXPECT_GT(zeros.size() / z.size(), 1500u);
    EXPECT_EQ(decode_with(m, z, back, set), GCOMP_OK);
    EXPECT_TRUE(back == zeros);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
