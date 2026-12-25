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
 * @file test_stack_residue.cpp
 *
 * What a deflate decoder was given to decode is not left on the stack of the
 * thread that ran it.  Each case decodes on a thread whose stack is the test's
 * own, so that what the thread left stays there, and then searches it.
 *
 * The failures this guards against showed on AArch64 only: a variadic
 * function saving vector registers that still held copied bytes, and a
 * decoded byte saved across a call.
 *
 * Skipped under ThreadSanitizer, which calls into its runtime at each memory
 * access, so values are saved to the stack that no other build saves.
 */

#include <gtest/gtest.h>

#ifdef __linux__

#include <cstdint>
#include <cstring>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/stream.h>
#include <pthread.h>
#include <sys/mman.h>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

constexpr size_t kStack = size_t{1} << 23;

struct Job {
  const Bytes * in;
  Bytes * out;
  gcomp_decoder_t * decoder;
  size_t window;
  gcomp_status_t status;
};

void * decode(void * arg) {
  Job * job = static_cast<Job *>(arg);
  gcomp_buffer_t in = {job->in->data(), job->in->size(), 0};
  size_t at = 0;
  do {
    const size_t left = job->out->size() - at;
    gcomp_buffer_t out = {job->out->data() + at,
        left < job->window ? left : job->window, 0};
    const size_t before = in.used;
    job->status = gcomp_decoder_update(job->decoder, &in, &out);
    at += out.used;
    if (in.used == before && out.used == 0) {
      break;
    }
  } while (job->status == GCOMP_OK);
  return nullptr;
}

/// Decodes @p in, @p window bytes of output at a time, on a thread whose stack
/// is @p stack, and says how that ended.
gcomp_status_t decodeOn(void * stack, const Bytes & in, size_t window) {
  Bytes out(4096);
  Job job = {&in, &out, nullptr, window, GCOMP_OK};
  EXPECT_EQ(gcomp_decoder_create(
                gcomp_registry_default(), "deflate", nullptr, &job.decoder),
      GCOMP_OK);
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstack(&attr, stack, kStack);
  pthread_t thread;
  EXPECT_EQ(pthread_create(&thread, &attr, decode, &job), 0);
  pthread_join(thread, nullptr);
  pthread_attr_destroy(&attr);
  gcomp_decoder_destroy(job.decoder);
  return job.status;
}

struct Stack {
  uint8_t * p = static_cast<uint8_t *>(mmap(nullptr, kStack,
      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  ~Stack() { munmap(p, kStack); }
};

TEST(StackResidue, BytesCopiedBeforeAnErrorAreNotLeft) {
#ifdef __SANITIZE_THREAD__
  GTEST_SKIP() << "ThreadSanitizer saves values to the stack itself";
#endif
  // Letters that occur nowhere else, kept inverted except where they are used.
  Bytes hidden(16);
  for (size_t i = 0; i < hidden.size(); i++) {
    hidden[i] = static_cast<uint8_t>(~('a' + (i * 11 + 3) % 26));
  }
  // A stored block of 200 bytes, then a block of the reserved type.
  Bytes in = {0x00, 200, 0, 255 - 200, 255};
  for (size_t i = 0; i < 200; i++) {
    in.push_back(static_cast<uint8_t>(~hidden[i % hidden.size()]));
  }
  in.push_back(0x06);

  Stack stack;
  ASSERT_NE(stack.p, MAP_FAILED);
  ASSERT_EQ(decodeOn(stack.p, in, 4096), GCOMP_ERR_CORRUPT);
  for (size_t at = 0; at + hidden.size() <= kStack; at++) {
    size_t same = 0;
    while (same < hidden.size() &&
        stack.p[at + same] == static_cast<uint8_t>(~hidden[same])) {
      same++;
    }
    ASSERT_LT(same, hidden.size()) << kStack - at << " bytes from the top";
  }
}

// One byte is everywhere by chance.  A place that holds each run's own byte,
// run after run, is one the decoder wrote it to.
TEST(StackResidue, ADecodedByteIsNotLeft) {
#ifdef __SANITIZE_THREAD__
  GTEST_SKIP() << "ThreadSanitizer saves values to the stack itself";
#endif
  const uint8_t each[] = {0x5A, 0xC7, 0x39, 0xE4, 0x8B, 0x72, 0xAF, 0x1D};
  // Output that arrives a few bytes at a time, and all at once.
  for (size_t window : {size_t{1}, size_t{7}, size_t{4096}}) {
    Stack stack;
    ASSERT_NE(stack.p, MAP_FAILED);
    Bytes held(kStack, 1);
    for (uint8_t v : each) {
      // Huffman literals, cut off before the end of the block.
      const Bytes plain(600, v);
      Bytes in(2048);
      size_t used = 0;
      gcomp_options_t * options = nullptr;
      ASSERT_EQ(gcomp_options_create(&options), GCOMP_OK);
      ASSERT_EQ(
          gcomp_options_set_string(options, "deflate.strategy", "huffman_only"),
          GCOMP_OK);
      ASSERT_EQ(gcomp_encode_buffer(gcomp_registry_default(), "deflate",
                    options, plain.data(), plain.size(), in.data(), in.size(),
                    &used),
          GCOMP_OK);
      gcomp_options_destroy(options);
      in.resize(used - 2);

      memset(stack.p, 0, kStack);
      ASSERT_EQ(decodeOn(stack.p, in, window), GCOMP_OK);
      for (size_t at = 0; at < kStack; at++) {
        held[at] &= stack.p[at] == v;
      }
    }
    for (size_t at = 0; at < kStack; at++) {
      ASSERT_FALSE(held[at])
          << "window " << window << ": " << kStack - at << " bytes from the top";
    }
  }
}

} // namespace

#endif // __linux__

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
