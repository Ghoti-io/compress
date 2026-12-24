/**
 * @file test_zstd_allocator.cpp
 *
 * Custom allocator tests for the Zstd implementation in the Ghoti.io Compress
 * library.
 *
 * Tests verify that:
 * - Encoder and decoder correctly use custom allocators from the registry
 * - All allocations and frees go through the custom allocator
 * - Memory tracking is accurate
 * - Proper cleanup on destroy
 * - Allocation failure handling
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "../common/test_helpers.h"
#include <atomic>
#include <cstring>
#include <thread>
#include <ghoti.io/compress/allocator.h>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
#include <ghoti.io/compress/zstd.h>
#include <gtest/gtest.h>
#include <vector>

// Custom allocator that tracks allocations
struct TrackingAllocator {
  size_t alloc_count = 0;
  size_t free_count = 0;
  size_t total_allocated = 0;
  size_t current_allocated = 0;
  size_t peak_allocated = 0;
  bool fail_next = false;
  bool fail_all = false;
};

static void * tracking_malloc(void * ctx, size_t size) {
  TrackingAllocator * tracker = static_cast<TrackingAllocator *>(ctx);
  if (tracker->fail_next || tracker->fail_all) {
    tracker->fail_next = false;
    return nullptr;
  }
  void * ptr = malloc(size);
  if (ptr) {
    tracker->alloc_count++;
    tracker->total_allocated += size;
    tracker->current_allocated += size;
    if (tracker->current_allocated > tracker->peak_allocated) {
      tracker->peak_allocated = tracker->current_allocated;
    }
  }
  return ptr;
}

static void * tracking_calloc(void * ctx, size_t count, size_t size) {
  TrackingAllocator * tracker = static_cast<TrackingAllocator *>(ctx);
  if (tracker->fail_next || tracker->fail_all) {
    tracker->fail_next = false;
    return nullptr;
  }
  void * ptr = calloc(count, size);
  if (ptr) {
    tracker->alloc_count++;
    tracker->total_allocated += count * size;
    tracker->current_allocated += count * size;
    if (tracker->current_allocated > tracker->peak_allocated) {
      tracker->peak_allocated = tracker->current_allocated;
    }
  }
  return ptr;
}

static void tracking_free(void * ctx, void * ptr) {
  if (!ptr)
    return;
  TrackingAllocator * tracker = static_cast<TrackingAllocator *>(ctx);
  tracker->free_count++;
  // Note: We can't track exact size of freed memory without more complex
  // tracking
  free(ptr);
}

static void * tracking_realloc(void * ctx, void * ptr, size_t size) {
  TrackingAllocator * tracker = static_cast<TrackingAllocator *>(ctx);
  if (tracker->fail_next || tracker->fail_all) {
    tracker->fail_next = false;
    return nullptr;
  }
  void * new_ptr = realloc(ptr, size);
  if (new_ptr && !ptr) {
    // New allocation
    tracker->alloc_count++;
    tracker->total_allocated += size;
    tracker->current_allocated += size;
    if (tracker->current_allocated > tracker->peak_allocated) {
      tracker->peak_allocated = tracker->current_allocated;
    }
  }
  return new_ptr;
}

class ZstdAllocatorTest : public ::testing::Test {
protected:
  void SetUp() override {
    tracker_ = TrackingAllocator();
    allocator_.ctx = &tracker_;
    allocator_.malloc_fn = tracking_malloc;
    allocator_.calloc_fn = tracking_calloc;
    allocator_.realloc_fn = tracking_realloc;
    allocator_.free_fn = tracking_free;

    // Create registry with custom allocator
    gcomp_status_t status =
        gcomp_registry_create(&allocator_, &custom_registry_);
    ASSERT_EQ(status, GCOMP_OK);
    ASSERT_NE(custom_registry_, nullptr);

    // Register zstd method
    status = gcomp_method_zstd_register(custom_registry_);
    ASSERT_EQ(status, GCOMP_OK);
  }

  void TearDown() override {
    if (custom_registry_) {
      gcomp_registry_destroy(custom_registry_);
      custom_registry_ = nullptr;
    }
  }

  // Helper: Compress with custom registry
  std::vector<uint8_t> compress(
      const void * data, size_t len, gcomp_options_t * opts = nullptr) {
    gcomp_encoder_t * encoder = nullptr;
    gcomp_status_t status =
        gcomp_encoder_create(custom_registry_, "zstd", opts, &encoder);
    if (status != GCOMP_OK) {
      return {};
    }

    std::vector<uint8_t> result(len * 2 + 4096);
    gcomp_buffer_t in_buf = {const_cast<void *>(data), len, 0};
    gcomp_buffer_t out_buf = {result.data(), result.size(), 0};

    status = gcomp_encoder_update(encoder, &in_buf, &out_buf);
    if (status != GCOMP_OK) {
      gcomp_encoder_destroy(encoder);
      return {};
    }

    status = gcomp_encoder_finish(encoder, &out_buf);
    if (status != GCOMP_OK) {
      gcomp_encoder_destroy(encoder);
      return {};
    }

    result.resize(out_buf.used);
    gcomp_encoder_destroy(encoder);
    return result;
  }

  // Helper: Decompress with custom registry
  std::vector<uint8_t> decompress(const void * data, size_t len,
      gcomp_options_t * opts = nullptr, gcomp_status_t * status_out = nullptr) {
    gcomp_decoder_t * decoder = nullptr;
    gcomp_status_t status =
        gcomp_decoder_create(custom_registry_, "zstd", opts, &decoder);
    if (status != GCOMP_OK) {
      if (status_out)
        *status_out = status;
      return {};
    }

    std::vector<uint8_t> result(len * 100 + 65536);
    gcomp_buffer_t in_buf = {const_cast<void *>(data), len, 0};
    gcomp_buffer_t out_buf = {result.data(), result.size(), 0};

    status = gcomp_decoder_update(decoder, &in_buf, &out_buf);
    if (status != GCOMP_OK) {
      if (status_out)
        *status_out = status;
      gcomp_decoder_destroy(decoder);
      return {};
    }

    status = gcomp_decoder_finish(decoder, &out_buf);
    if (status_out)
      *status_out = status;

    result.resize(out_buf.used);
    gcomp_decoder_destroy(decoder);
    return result;
  }

  TrackingAllocator tracker_;
  gcomp_allocator_t allocator_;
  gcomp_registry_t * custom_registry_ = nullptr;
};

//
// Basic Allocator Usage Tests
//

TEST_F(ZstdAllocatorTest, EncoderUsesCustomAllocator) {
  // Reset tracker counts (registry creation allocates)
  size_t initial_allocs = tracker_.alloc_count;

  std::vector<uint8_t> input = {'H', 'e', 'l', 'l', 'o'};
  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  // Encoder should have made allocations through our allocator
  EXPECT_GT(tracker_.alloc_count, initial_allocs);
}

TEST_F(ZstdAllocatorTest, DecoderUsesCustomAllocator) {
  // First compress some data
  std::vector<uint8_t> input = {'T', 'e', 's', 't'};
  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  // Reset tracker counts
  size_t initial_allocs = tracker_.alloc_count;

  // Decompress
  auto decompressed = decompress(compressed.data(), compressed.size());
  ASSERT_EQ(decompressed.size(), input.size());

  // Decoder should have made allocations through our allocator
  EXPECT_GT(tracker_.alloc_count, initial_allocs);
}

// A window the memory limit refuses must not be allocated on the way to
// being refused.
//
// zstd.window_log is the caller's to choose and 31 is a legal choice, worth
// 2 GB of history. The limit is what says this encoder may not have it. The
// check used to run after every buffer was allocated, so the 2 GB was
// allocated and then turned down - free on Linux, where an untouched mapping
// is backed by no pages, and real under a cgroup cap, with overcommit off, on
// Windows, and under Valgrind.
//
// The custom allocator is what makes this observable: total_allocated counts
// every byte the encoder asked for, whether or not the system ever backed it.
TEST_F(ZstdAllocatorTest, ARefusedWindowIsNeverAllocated) {
  size_t before = tracker_.total_allocated;

  gcomp_options_t * opts = nullptr;
  ASSERT_EQ(gcomp_options_create(&opts), GCOMP_OK);
  // 2 GB of window against the default 256 MiB budget.
  ASSERT_EQ(gcomp_options_set_uint64(opts, "zstd.window_log", 31), GCOMP_OK);

  gcomp_encoder_t * encoder = nullptr;
  EXPECT_EQ(gcomp_encoder_create(custom_registry_, "zstd", opts, &encoder),
      GCOMP_ERR_LIMIT);
  gcomp_encoder_destroy(encoder);
  gcomp_options_destroy(opts);

  // What a refusal is allowed to cost: the state structure and the options
  // read into it. Before the projection this was over two gigabytes.
  const size_t kRefusalBudget = 1u * 1024u * 1024u;
  EXPECT_LT(tracker_.total_allocated - before, kRefusalBudget)
      << "a refused encoder allocated "
      << (tracker_.total_allocated - before)
      << " bytes; limits.max_memory_bytes is being checked after the "
         "allocation it is meant to prevent";
}

// The same request with the budget lifted is still allowed, so the projection
// refuses what the limit refuses and nothing more.
TEST_F(ZstdAllocatorTest, AnUnlimitedBudgetStillGetsItsWindow) {
  gcomp_options_t * opts = nullptr;
  ASSERT_EQ(gcomp_options_create(&opts), GCOMP_OK);
  // 64 MB of window, and a budget that allows it. Not the 2 GB above: this
  // one actually allocates, and it runs under Valgrind too.
  ASSERT_EQ(gcomp_options_set_uint64(opts, "zstd.window_log", 26), GCOMP_OK);
  ASSERT_EQ(gcomp_options_set_uint64(opts, "limits.max_memory_bytes", 0),
      GCOMP_OK);

  gcomp_encoder_t * encoder = nullptr;
  EXPECT_EQ(
      gcomp_encoder_create(custom_registry_, "zstd", opts, &encoder), GCOMP_OK);
  gcomp_encoder_destroy(encoder);
  gcomp_options_destroy(opts);
}

TEST_F(ZstdAllocatorTest, EncoderCleansUpOnDestroy) {
  size_t initial_frees = tracker_.free_count;

  // Create and destroy encoder
  {
    gcomp_encoder_t * encoder = nullptr;
    gcomp_status_t status =
        gcomp_encoder_create(custom_registry_, "zstd", nullptr, &encoder);
    ASSERT_EQ(status, GCOMP_OK);
    ASSERT_NE(encoder, nullptr);

    gcomp_encoder_destroy(encoder);
  }

  // Should have freed allocations
  EXPECT_GT(tracker_.free_count, initial_frees);
}

TEST_F(ZstdAllocatorTest, DecoderCleansUpOnDestroy) {
  size_t initial_frees = tracker_.free_count;

  // Create and destroy decoder
  {
    gcomp_decoder_t * decoder = nullptr;
    gcomp_status_t status =
        gcomp_decoder_create(custom_registry_, "zstd", nullptr, &decoder);
    ASSERT_EQ(status, GCOMP_OK);
    ASSERT_NE(decoder, nullptr);

    gcomp_decoder_destroy(decoder);
  }

  // Should have freed allocations
  EXPECT_GT(tracker_.free_count, initial_frees);
}

//
// Roundtrip with Custom Allocator
//

TEST_F(ZstdAllocatorTest, RoundtripWithCustomAllocator) {
  std::vector<uint8_t> input(1000);
  for (size_t i = 0; i < input.size(); i++) {
    input[i] = static_cast<uint8_t>(i * 7 + 13);
  }

  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  auto decompressed = decompress(compressed.data(), compressed.size());
  ASSERT_EQ(decompressed.size(), input.size());
  EXPECT_EQ(memcmp(decompressed.data(), input.data(), input.size()), 0);
}

TEST_F(ZstdAllocatorTest, RLERoundtripWithCustomAllocator) {
  std::vector<uint8_t> input(1000, 'A');

  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  auto decompressed = decompress(compressed.data(), compressed.size());
  ASSERT_EQ(decompressed.size(), input.size());
  EXPECT_EQ(memcmp(decompressed.data(), input.data(), input.size()), 0);
}

//
// Allocation Tracking Tests
//

TEST_F(ZstdAllocatorTest, TracksTotalAllocated) {
  size_t initial_total = tracker_.total_allocated;

  std::vector<uint8_t> input(5000);
  for (size_t i = 0; i < input.size(); i++) {
    input[i] = static_cast<uint8_t>(i);
  }

  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  // Should have allocated memory for state, buffers, etc.
  EXPECT_GT(tracker_.total_allocated, initial_total);
}

TEST_F(ZstdAllocatorTest, PeakMemoryTracked) {
  // Large data to ensure meaningful memory usage
  std::vector<uint8_t> input(50000);
  for (size_t i = 0; i < input.size(); i++) {
    input[i] = static_cast<uint8_t>(i * 3);
  }

  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  // Peak should be non-trivial
  EXPECT_GT(tracker_.peak_allocated, 10000);
}

TEST_F(ZstdAllocatorTest, MemoryTrackingAllocationsMatchFrees) {
  // Verify every allocation is freed (no leaked blocks).
  // After create/use/destroy of encoder and decoder, alloc_count should equal
  // free_count for the zstd operations (registry may have extra allocs).
  size_t initial_alloc = tracker_.alloc_count;
  size_t initial_free = tracker_.free_count;

  std::vector<uint8_t> input = {'M', 'e', 'm', 'o', 'r', 'y'};
  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  auto decompressed = decompress(compressed.data(), compressed.size());
  ASSERT_EQ(decompressed.size(), input.size());

  // Every allocation from encoder/decoder create/use/destroy should have been
  // freed. So the delta in allocs should equal the delta in frees.
  size_t alloc_delta = tracker_.alloc_count - initial_alloc;
  size_t free_delta = tracker_.free_count - initial_free;
  EXPECT_EQ(alloc_delta, free_delta)
      << "Allocations and frees should match (no leaked blocks)";
}

//
// Multiple Operations Tests
//

TEST_F(ZstdAllocatorTest, MultipleEncodersSequential) {
  std::vector<uint8_t> input = {'D', 'a', 't', 'a'};

  for (int i = 0; i < 5; i++) {
    auto compressed = compress(input.data(), input.size());
    ASSERT_FALSE(compressed.empty()) << "Iteration " << i;
  }

  // Allocations and frees should balance reasonably
  // (Note: exact balance depends on internal pooling/caching)
  EXPECT_GT(tracker_.alloc_count, 0);
  EXPECT_GT(tracker_.free_count, 0);
}

TEST_F(ZstdAllocatorTest, MultipleDecodersSequential) {
  std::vector<uint8_t> input = {'T', 'e', 's', 't'};
  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  for (int i = 0; i < 5; i++) {
    auto decompressed = decompress(compressed.data(), compressed.size());
    ASSERT_EQ(decompressed.size(), input.size()) << "Iteration " << i;
  }

  EXPECT_GT(tracker_.alloc_count, 0);
  EXPECT_GT(tracker_.free_count, 0);
}

//
// Reset Tests with Custom Allocator
//

TEST_F(ZstdAllocatorTest, EncoderResetRetainsBuffers) {
  gcomp_encoder_t * encoder = nullptr;
  gcomp_status_t status =
      gcomp_encoder_create(custom_registry_, "zstd", nullptr, &encoder);
  ASSERT_EQ(status, GCOMP_OK);

  // First encode
  std::vector<uint8_t> input1 = {'F', 'i', 'r', 's', 't'};
  std::vector<uint8_t> output1(1024);
  gcomp_buffer_t in_buf = {input1.data(), input1.size(), 0};
  gcomp_buffer_t out_buf = {output1.data(), output1.size(), 0};

  status = gcomp_encoder_update(encoder, &in_buf, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);
  status = gcomp_encoder_finish(encoder, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);

  size_t allocs_after_first = tracker_.alloc_count;

  // Reset
  status = gcomp_encoder_reset(encoder);
  ASSERT_EQ(status, GCOMP_OK);

  // Second encode - should reuse buffers (minimal new allocations)
  std::vector<uint8_t> input2 = {'S', 'e', 'c', 'o', 'n', 'd'};
  std::vector<uint8_t> output2(1024);
  in_buf = {input2.data(), input2.size(), 0};
  out_buf = {output2.data(), output2.size(), 0};
  out_buf.used = 0;

  status = gcomp_encoder_update(encoder, &in_buf, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);
  status = gcomp_encoder_finish(encoder, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);

  // Check minimal new allocations after reset (buffers retained)
  // Allow some allocations for header rebuilding, etc.
  size_t new_allocs = tracker_.alloc_count - allocs_after_first;
  EXPECT_LE(new_allocs, 2) << "Expected minimal allocations after reset";

  gcomp_encoder_destroy(encoder);
}

TEST_F(ZstdAllocatorTest, DecoderResetRetainsBuffers) {
  // First create some compressed data
  std::vector<uint8_t> input = {'T', 'e', 's', 't'};
  auto compressed = compress(input.data(), input.size());
  ASSERT_FALSE(compressed.empty());

  gcomp_decoder_t * decoder = nullptr;
  gcomp_status_t status =
      gcomp_decoder_create(custom_registry_, "zstd", nullptr, &decoder);
  ASSERT_EQ(status, GCOMP_OK);

  // First decode
  std::vector<uint8_t> output1(1024);
  gcomp_buffer_t in_buf = {compressed.data(), compressed.size(), 0};
  gcomp_buffer_t out_buf = {output1.data(), output1.size(), 0};

  status = gcomp_decoder_update(decoder, &in_buf, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);
  status = gcomp_decoder_finish(decoder, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);

  size_t allocs_after_first = tracker_.alloc_count;

  // Reset
  status = gcomp_decoder_reset(decoder);
  ASSERT_EQ(status, GCOMP_OK);

  // Second decode - should reuse buffers
  std::vector<uint8_t> output2(1024);
  in_buf = {compressed.data(), compressed.size(), 0};
  out_buf = {output2.data(), output2.size(), 0};

  status = gcomp_decoder_update(decoder, &in_buf, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);
  status = gcomp_decoder_finish(decoder, &out_buf);
  ASSERT_EQ(status, GCOMP_OK);

  // Check minimal new allocations after reset (buffers retained)
  size_t new_allocs = tracker_.alloc_count - allocs_after_first;
  EXPECT_LE(new_allocs, 2) << "Expected minimal allocations after reset";

  gcomp_decoder_destroy(decoder);
}

namespace {

// Counts the allocations made on threads other than the one that built it.
struct ForeignCount {
  std::thread::id home = std::this_thread::get_id();
  std::atomic<size_t> foreign{0};
  void note() {
    if (std::this_thread::get_id() != home) {
      foreign++;
    }
  }
};

void * fc_malloc(void * c, size_t n) {
  static_cast<ForeignCount *>(c)->note();
  return std::malloc(n);
}
void * fc_calloc(void * c, size_t n, size_t m) {
  static_cast<ForeignCount *>(c)->note();
  return std::calloc(n, m);
}
void * fc_realloc(void * c, void * p, size_t n) {
  static_cast<ForeignCount *>(c)->note();
  return std::realloc(p, n);
}
void fc_free(void *, void * p) { std::free(p); }

} // namespace

// What a worker needs while it compresses comes from the registry's allocator,
// as everything else does.
TEST(ZstdParallelAllocator, WorkersUseTheCallersAllocator) {
  ForeignCount count;
  gcomp_allocator_t alloc = {&count, fc_malloc, fc_calloc, fc_realloc, fc_free};
  gcomp_registry_t * reg = nullptr;
  ASSERT_EQ(gcomp_registry_create(&alloc, &reg), GCOMP_OK);
  ASSERT_EQ(gcomp_method_zstd_register(reg), GCOMP_OK);
  gcomp_options_t * o = nullptr;
  ASSERT_EQ(gcomp_options_create(&o), GCOMP_OK);
  ASSERT_EQ(gcomp_options_set_uint64(o, "threads.count", 4), GCOMP_OK);

  // Skewed bytes, so that literals are entropy coded, which takes scratch.
  std::vector<uint8_t> data(4u << 20);
  uint32_t x = 1;
  for (size_t i = 0; i < data.size(); i++) {
    x = x * 1103515245u + 12345u;
    data[i] = (uint8_t)('a' + ((x >> 24) & (x >> 16) & 31));
  }
  std::vector<uint8_t> out(data.size() + 4096);
  size_t n = 0;
  ASSERT_EQ(gcomp_encode_buffer(reg, "zstd", o, data.data(), data.size(),
                out.data(), out.size(), &n),
      GCOMP_OK);
  EXPECT_GT(count.foreign.load(), 0u);

  gcomp_options_destroy(o);
  gcomp_registry_destroy(reg);
}
int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
