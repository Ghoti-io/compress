/**
 * @file test_limits.cpp
 *
 * Unit tests for the limits API in the Ghoti.io Compress library.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include "test_helpers.h"
#include <cstdint>
#include <ghoti.io/compress/brotli.h>
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/filter.h>
#include <ghoti.io/compress/lzma.h>
#include <ghoti.io/compress/rle.h>
#include <ghoti.io/compress/xz.h>
#include <ghoti.io/compress/errors.h>
#include <ghoti.io/compress/limits.h>
#include <ghoti.io/compress/options.h>
#include <ghoti.io/compress/registry.h>
#include <ghoti.io/compress/stream.h>
#include <gtest/gtest.h>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

class LimitsTest : public ::testing::Test {
protected:
  void SetUp() override {
    // Create a fresh options object for each test
    gcomp_options_create(&options_);
  }

  void TearDown() override {
    if (options_ != nullptr) {
      gcomp_options_destroy(options_);
      options_ = nullptr;
    }
  }

  gcomp_options_t * options_ = nullptr;
};

// Test gcomp_limits_read_output_max()
TEST_F(LimitsTest, ReadOutputMaxWithDefault) {
  uint64_t default_val = 1024;
  uint64_t result = gcomp_limits_read_output_max(options_, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadOutputMaxWithNullOptions) {
  uint64_t default_val = 1024;
  uint64_t result = gcomp_limits_read_output_max(nullptr, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadOutputMaxFromOptions) {
  uint64_t set_value = 2048;
  ASSERT_EQ(
      gcomp_options_set_uint64(options_, "limits.max_output_bytes", set_value),
      GCOMP_OK);

  uint64_t default_val = 1024;
  uint64_t result = gcomp_limits_read_output_max(options_, default_val);
  EXPECT_EQ(result, set_value);
}

TEST_F(LimitsTest, ReadOutputMaxZeroUnlimited) {
  uint64_t set_value = 0; // 0 means unlimited
  ASSERT_EQ(
      gcomp_options_set_uint64(options_, "limits.max_output_bytes", set_value),
      GCOMP_OK);

  uint64_t default_val = 1024;
  uint64_t result = gcomp_limits_read_output_max(options_, default_val);
  EXPECT_EQ(result, 0);
}

// Test gcomp_limits_read_memory_max()
TEST_F(LimitsTest, ReadMemoryMaxWithDefault) {
  uint64_t default_val = 512;
  uint64_t result = gcomp_limits_read_memory_max(options_, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadMemoryMaxWithNullOptions) {
  uint64_t default_val = 512;
  uint64_t result = gcomp_limits_read_memory_max(nullptr, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadMemoryMaxFromOptions) {
  uint64_t set_value = 1024;
  ASSERT_EQ(
      gcomp_options_set_uint64(options_, "limits.max_memory_bytes", set_value),
      GCOMP_OK);

  uint64_t default_val = 512;
  uint64_t result = gcomp_limits_read_memory_max(options_, default_val);
  EXPECT_EQ(result, set_value);
}

// Test gcomp_limits_read_window_max()
TEST_F(LimitsTest, ReadWindowMaxWithDefault) {
  uint64_t default_val = 32768;
  uint64_t result = gcomp_limits_read_window_max(options_, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadWindowMaxWithNullOptions) {
  uint64_t default_val = 32768;
  uint64_t result = gcomp_limits_read_window_max(nullptr, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadWindowMaxFromOptions) {
  uint64_t set_value = 65536;
  ASSERT_EQ(
      gcomp_options_set_uint64(options_, "limits.max_window_bytes", set_value),
      GCOMP_OK);

  uint64_t default_val = 32768;
  uint64_t result = gcomp_limits_read_window_max(options_, default_val);
  EXPECT_EQ(result, set_value);
}

// Test gcomp_limits_check_output()
TEST_F(LimitsTest, CheckOutputWithinLimit) {
  size_t current = 100;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_limits_check_output(current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckOutputAtLimit) {
  size_t current = 200;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_limits_check_output(current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckOutputOverLimit) {
  size_t current = 300;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_limits_check_output(current, limit);
  EXPECT_EQ(status, GCOMP_ERR_LIMIT);
}

TEST_F(LimitsTest, CheckOutputUnlimited) {
  size_t current = SIZE_MAX;
  uint64_t limit = 0; // 0 means unlimited
  gcomp_status_t status = gcomp_limits_check_output(current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckOutputZeroLimit) {
  size_t current = 0;
  uint64_t limit = 0; // 0 means unlimited
  gcomp_status_t status = gcomp_limits_check_output(current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

// Test gcomp_limits_check_memory()
TEST_F(LimitsTest, CheckMemoryWithinLimit) {
  size_t current = 100;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_limits_check_memory(current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckMemoryAtLimit) {
  size_t current = 200;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_limits_check_memory(current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckMemoryOverLimit) {
  size_t current = 300;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_limits_check_memory(current, limit);
  EXPECT_EQ(status, GCOMP_ERR_LIMIT);
}

TEST_F(LimitsTest, CheckMemoryUnlimited) {
  size_t current = SIZE_MAX;
  uint64_t limit = 0; // 0 means unlimited
  gcomp_status_t status = gcomp_limits_check_memory(current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

// Test gcomp_memory_track_alloc()
TEST_F(LimitsTest, MemoryTrackAllocBasic) {
  gcomp_memory_tracker_t tracker = {0};
  gcomp_memory_track_alloc(&tracker, 100);
  EXPECT_EQ(tracker.current_bytes, 100);
}

TEST_F(LimitsTest, MemoryTrackAllocMultiple) {
  gcomp_memory_tracker_t tracker = {0};
  gcomp_memory_track_alloc(&tracker, 100);
  gcomp_memory_track_alloc(&tracker, 50);
  gcomp_memory_track_alloc(&tracker, 25);
  EXPECT_EQ(tracker.current_bytes, 175);
}

TEST_F(LimitsTest, MemoryTrackAllocNullPointer) {
  // Should not crash
  gcomp_memory_track_alloc(nullptr, 100);
}

TEST_F(LimitsTest, MemoryTrackAllocOverflow) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = SIZE_MAX - 50;
  gcomp_memory_track_alloc(&tracker, 100); // Would overflow
  EXPECT_EQ(tracker.current_bytes, SIZE_MAX);
}

// Test gcomp_memory_track_free()
TEST_F(LimitsTest, MemoryTrackFreeBasic) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = 100;
  gcomp_memory_track_free(&tracker, 50);
  EXPECT_EQ(tracker.current_bytes, 50);
}

TEST_F(LimitsTest, MemoryTrackFreeMultiple) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = 200;
  gcomp_memory_track_free(&tracker, 50);
  gcomp_memory_track_free(&tracker, 75);
  EXPECT_EQ(tracker.current_bytes, 75);
}

TEST_F(LimitsTest, MemoryTrackFreeNullPointer) {
  // Should not crash
  gcomp_memory_track_free(nullptr, 100);
}

TEST_F(LimitsTest, MemoryTrackFreeUnderflow) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = 50;
  gcomp_memory_track_free(&tracker, 100); // Would underflow
  EXPECT_EQ(tracker.current_bytes, 0);
}

TEST_F(LimitsTest, MemoryTrackFreeToZero) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = 100;
  gcomp_memory_track_free(&tracker, 100);
  EXPECT_EQ(tracker.current_bytes, 0);
}

// Test gcomp_memory_check_limit()
TEST_F(LimitsTest, MemoryCheckLimitWithinLimit) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = 100;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_memory_check_limit(&tracker, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, MemoryCheckLimitAtLimit) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = 200;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_memory_check_limit(&tracker, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, MemoryCheckLimitOverLimit) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = 300;
  uint64_t limit = 200;
  gcomp_status_t status = gcomp_memory_check_limit(&tracker, limit);
  EXPECT_EQ(status, GCOMP_ERR_LIMIT);
}

TEST_F(LimitsTest, MemoryCheckLimitUnlimited) {
  gcomp_memory_tracker_t tracker = {0};
  tracker.current_bytes = SIZE_MAX;
  uint64_t limit = 0; // 0 means unlimited
  gcomp_status_t status = gcomp_memory_check_limit(&tracker, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, MemoryCheckLimitNullPointer) {
  gcomp_status_t status = gcomp_memory_check_limit(nullptr, 100);
  EXPECT_EQ(status, GCOMP_ERR_INVALID_ARG);
}

// Test round-trip: set limit, read it, check it
TEST_F(LimitsTest, RoundTripOutputLimit) {
  uint64_t set_value = 4096;
  ASSERT_EQ(
      gcomp_options_set_uint64(options_, "limits.max_output_bytes", set_value),
      GCOMP_OK);

  uint64_t read_value =
      gcomp_limits_read_output_max(options_, GCOMP_DEFAULT_MAX_OUTPUT_BYTES);
  EXPECT_EQ(read_value, set_value);

  // Check within limit
  EXPECT_EQ(gcomp_limits_check_output(1000, read_value), GCOMP_OK);
  // Check over limit
  EXPECT_EQ(gcomp_limits_check_output(5000, read_value), GCOMP_ERR_LIMIT);
}

// Test memory tracking with allocations and deallocations
TEST_F(LimitsTest, MemoryTrackingRoundTrip) {
  gcomp_memory_tracker_t tracker = {0};
  uint64_t limit = 1000;

  // Allocate some memory
  gcomp_memory_track_alloc(&tracker, 300);
  EXPECT_EQ(gcomp_memory_check_limit(&tracker, limit), GCOMP_OK);

  gcomp_memory_track_alloc(&tracker, 400);
  EXPECT_EQ(gcomp_memory_check_limit(&tracker, limit), GCOMP_OK);

  // This should exceed the limit (300 + 400 + 400 = 1100 > 1000)
  gcomp_memory_track_alloc(&tracker, 400);
  EXPECT_EQ(gcomp_memory_check_limit(&tracker, limit), GCOMP_ERR_LIMIT);

  // Free some memory (1100 - 200 = 900, now under limit)
  gcomp_memory_track_free(&tracker, 200);
  EXPECT_EQ(gcomp_memory_check_limit(&tracker, limit), GCOMP_OK);

  // Free more to get even further under limit
  gcomp_memory_track_free(&tracker, 500);
  EXPECT_EQ(gcomp_memory_check_limit(&tracker, limit), GCOMP_OK);
}

// Test edge cases: maximum values
TEST_F(LimitsTest, EdgeCaseMaximumValues) {
  uint64_t max_uint64 = UINT64_MAX;
  ASSERT_EQ(
      gcomp_options_set_uint64(options_, "limits.max_output_bytes", max_uint64),
      GCOMP_OK);

  uint64_t result = gcomp_limits_read_output_max(options_, 0);
  EXPECT_EQ(result, max_uint64);
}

// Test edge cases: very large current values
TEST_F(LimitsTest, EdgeCaseLargeCurrent) {
  size_t large_current = SIZE_MAX;
  uint64_t limit = SIZE_MAX;
  gcomp_status_t status = gcomp_limits_check_output(large_current, limit);
  EXPECT_EQ(status, GCOMP_OK);
}

//
// Tests for expansion ratio limit (decompression bomb protection)
//

// Test gcomp_limits_read_expansion_ratio_max()
TEST_F(LimitsTest, ReadExpansionRatioMaxWithDefault) {
  uint64_t default_val = 1000;
  uint64_t result =
      gcomp_limits_read_expansion_ratio_max(options_, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadExpansionRatioMaxWithNullOptions) {
  uint64_t default_val = 1000;
  uint64_t result = gcomp_limits_read_expansion_ratio_max(nullptr, default_val);
  EXPECT_EQ(result, default_val);
}

TEST_F(LimitsTest, ReadExpansionRatioMaxFromOptions) {
  uint64_t set_value = 500;
  ASSERT_EQ(gcomp_options_set_uint64(
                options_, "limits.max_expansion_ratio", set_value),
      GCOMP_OK);

  uint64_t default_val = 1000;
  uint64_t result =
      gcomp_limits_read_expansion_ratio_max(options_, default_val);
  EXPECT_EQ(result, set_value);
}

TEST_F(LimitsTest, ReadExpansionRatioMaxZeroUnlimited) {
  uint64_t set_value = 0; // 0 means unlimited
  ASSERT_EQ(gcomp_options_set_uint64(
                options_, "limits.max_expansion_ratio", set_value),
      GCOMP_OK);

  uint64_t default_val = 1000;
  uint64_t result =
      gcomp_limits_read_expansion_ratio_max(options_, default_val);
  EXPECT_EQ(result, 0);
}

// Test gcomp_limits_check_expansion_ratio()
TEST_F(LimitsTest, CheckExpansionRatioWithinLimit) {
  // 100 input, 1000 output, ratio = 10x, limit = 100x
  uint64_t input_bytes = 100;
  uint64_t output_bytes = 1000;
  uint64_t ratio_limit = 100;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckExpansionRatioAtLimit) {
  // 100 input, 10000 output, ratio = 100x, limit = 100x
  uint64_t input_bytes = 100;
  uint64_t output_bytes = 10000;
  uint64_t ratio_limit = 100;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckExpansionRatioOverLimit) {
  // 100 input, 10001 output, ratio > 100x, limit = 100x
  uint64_t input_bytes = 100;
  uint64_t output_bytes = 10001;
  uint64_t ratio_limit = 100;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_ERR_LIMIT);
}

TEST_F(LimitsTest, CheckExpansionRatioUnlimited) {
  // With ratio_limit = 0, any expansion should be allowed
  uint64_t input_bytes = 1;
  uint64_t output_bytes = UINT64_MAX;
  uint64_t ratio_limit = 0; // unlimited
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckExpansionRatioZeroInput) {
  // With 0 input bytes, ratio cannot be computed, should allow
  uint64_t input_bytes = 0;
  uint64_t output_bytes = 1000;
  uint64_t ratio_limit = 100;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckExpansionRatioZeroOutput) {
  // With 0 output bytes, ratio is 0, always within limit
  uint64_t input_bytes = 100;
  uint64_t output_bytes = 0;
  uint64_t ratio_limit = 100;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckExpansionRatioDefaultValue) {
  // Test with default ratio (1000x)
  // 1 KB input, 1000 KB output = 1000x ratio, should be exactly at limit
  uint64_t input_bytes = 1024;
  uint64_t output_bytes = 1024 * 1000; // Exactly 1000x
  uint64_t ratio_limit = GCOMP_DEFAULT_MAX_EXPANSION_RATIO;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_OK);

  // 1 KB input, slightly more than 1000 KB output, should exceed
  output_bytes = 1024 * 1000 + 1;
  status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_ERR_LIMIT);
}

TEST_F(LimitsTest, CheckExpansionRatioOverflowProtection) {
  // Test that the multiplication doesn't overflow
  // With very large ratio_limit * input_bytes that would overflow
  uint64_t input_bytes = UINT64_MAX / 100;
  uint64_t output_bytes = UINT64_MAX / 2;
  uint64_t ratio_limit = 200; // ratio_limit * input_bytes would overflow
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  // Since overflow would occur, the effective limit is infinite, so allow
  EXPECT_EQ(status, GCOMP_OK);
}

TEST_F(LimitsTest, CheckExpansionRatioTypicalBombScenario) {
  // Typical decompression bomb: 1 KB compressed -> 1 GB decompressed
  // Ratio = 1,000,000x, should exceed default limit of 1000x
  uint64_t input_bytes = 1024;               // 1 KB
  uint64_t output_bytes = 1024ULL * 1024 * 1024; // 1 GB
  uint64_t ratio_limit = GCOMP_DEFAULT_MAX_EXPANSION_RATIO;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_ERR_LIMIT);
}

TEST_F(LimitsTest, CheckExpansionRatioLegitimateHighRatio) {
  // Legitimate high-ratio data like all zeros
  // 1 KB compressed -> 900 KB decompressed (ratio ~900x)
  // Should be allowed with default 1000x limit
  uint64_t input_bytes = 1024;
  uint64_t output_bytes = 900 * 1024;
  uint64_t ratio_limit = GCOMP_DEFAULT_MAX_EXPANSION_RATIO;
  gcomp_status_t status =
      gcomp_limits_check_expansion_ratio(input_bytes, output_bytes, ratio_limit);
  EXPECT_EQ(status, GCOMP_OK);
}

// Test round-trip: set expansion ratio limit, read it, check it
TEST_F(LimitsTest, RoundTripExpansionRatioLimit) {
  uint64_t set_value = 50;
  ASSERT_EQ(gcomp_options_set_uint64(
                options_, "limits.max_expansion_ratio", set_value),
      GCOMP_OK);

  uint64_t read_value = gcomp_limits_read_expansion_ratio_max(
      options_, GCOMP_DEFAULT_MAX_EXPANSION_RATIO);
  EXPECT_EQ(read_value, set_value);

  // 100 input, 5000 output = 50x ratio, exactly at limit
  EXPECT_EQ(gcomp_limits_check_expansion_ratio(100, 5000, read_value), GCOMP_OK);
  // 100 input, 5001 output > 50x ratio, over limit
  EXPECT_EQ(
      gcomp_limits_check_expansion_ratio(100, 5001, read_value), GCOMP_ERR_LIMIT);
}

// A total past 4 GiB must not be truncated on its way to the check.
TEST_F(LimitsTest, CheckOutputTakesASizeWiderThanSizeT) {
  EXPECT_EQ(gcomp_limits_check_output(
                (uint64_t)1 << 33, (uint64_t)1 << 32),
      GCOMP_ERR_LIMIT);
  EXPECT_EQ(gcomp_limits_check_output(
                ((uint64_t)1 << 32) + 1u, (uint64_t)1 << 32),
      GCOMP_ERR_LIMIT);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// Encoders that allocate by their options refuse a memory limit those options
// cannot fit, at creation; with no limit, or a generous one, they work.
TEST(EncoderMemoryLimit, EncodersRefuseALimitTheyCannotFit) {
  const char * methods[] = {"deflate64", "bzip2", "lzma", "lzma2", "shrink",
      "reduce", "implode", "ppmd7", "ppmd8"};
  gcomp_registry_t * registry = gcomp_registry_default();
  for (const char * method : methods) {
    SCOPED_TRACE(method);
    gcomp_options_t * options = nullptr;
    ASSERT_EQ(gcomp_options_create(&options), GCOMP_OK);
    ASSERT_EQ(gcomp_options_set_uint64(
                  options, "limits.max_memory_bytes", 1000),
        GCOMP_OK);
    gcomp_encoder_t * encoder = nullptr;
    EXPECT_EQ(gcomp_encoder_create(registry, method, options, &encoder),
        GCOMP_ERR_LIMIT);
    gcomp_encoder_destroy(encoder);

    ASSERT_EQ(gcomp_options_set_uint64(
                  options, "limits.max_memory_bytes", 256u << 20),
        GCOMP_OK);
    encoder = nullptr;
    EXPECT_EQ(gcomp_encoder_create(registry, method, options, &encoder),
        GCOMP_OK);
    gcomp_encoder_destroy(encoder);
    encoder = nullptr;
    EXPECT_EQ(gcomp_encoder_create(registry, method, nullptr, &encoder),
        GCOMP_OK);
    gcomp_encoder_destroy(encoder);
    gcomp_options_destroy(options);
  }
}

// reduce and implode hold all their input, so the input counts too, and is
// refused before it is taken.
TEST(EncoderMemoryLimit, BufferingEncodersCountTheirInput) {
  gcomp_registry_t * registry = gcomp_registry_default();
  std::vector<uint8_t> data(1u << 20, 'a'), out(1u << 16);
  for (const char * method : {"reduce", "implode"}) {
    SCOPED_TRACE(method);
    gcomp_options_t * options = nullptr;
    ASSERT_EQ(gcomp_options_create(&options), GCOMP_OK);
    ASSERT_EQ(gcomp_options_set_uint64(
                  options, "limits.max_memory_bytes", 2u << 20),
        GCOMP_OK);
    gcomp_encoder_t * encoder = nullptr;
    ASSERT_EQ(gcomp_encoder_create(registry, method, options, &encoder),
        GCOMP_OK);
    gcomp_buffer_t in = {data.data(), 1000, 0};
    gcomp_buffer_t ob = {out.data(), out.size(), 0};
    EXPECT_EQ(gcomp_encoder_update(encoder, &in, &ob), GCOMP_OK);
    in = {data.data(), data.size(), 0};
    EXPECT_EQ(gcomp_encoder_update(encoder, &in, &ob), GCOMP_ERR_LIMIT);
    EXPECT_EQ(in.used, 0u);
    EXPECT_EQ(gcomp_encoder_finish(encoder, &ob), GCOMP_OK);
    gcomp_encoder_destroy(encoder);
    gcomp_options_destroy(options);
  }
}

namespace {

// An allocator that records the most that was held at once.
struct Peak {
  std::mutex lock;
  std::map<void *, size_t> live;
  size_t now = 0, peak = 0;
  void add(void * p, size_t n) {
    std::lock_guard<std::mutex> g(lock);
    live[p] = n;
    now += n;
    if (now > peak) {
      peak = now;
    }
  }
  void drop(void * p) {
    std::lock_guard<std::mutex> g(lock);
    auto it = live.find(p);
    if (it != live.end()) {
      now -= it->second;
      live.erase(it);
    }
  }
};

void * peak_malloc(void * ctx, size_t n) {
  void * p = std::malloc(n);
  if (p) {
    static_cast<Peak *>(ctx)->add(p, n);
  }
  return p;
}
void * peak_calloc(void * ctx, size_t count, size_t n) {
  void * p = std::calloc(count, n);
  if (p) {
    static_cast<Peak *>(ctx)->add(p, count * n);
  }
  return p;
}
void * peak_realloc(void * ctx, void * old, size_t n) {
  if (old) {
    static_cast<Peak *>(ctx)->drop(old);
  }
  void * p = std::realloc(old, n);
  if (p) {
    static_cast<Peak *>(ctx)->add(p, n);
  }
  return p;
}
void peak_free(void * ctx, void * p) {
  if (p) {
    static_cast<Peak *>(ctx)->drop(p);
  }
  std::free(p);
}

struct PeakRegistry {
  Peak peak;
  gcomp_allocator_t alloc = {
      &peak, peak_malloc, peak_calloc, peak_realloc, peak_free};
  gcomp_registry_t * reg = nullptr;
  PeakRegistry() {
    EXPECT_EQ(gcomp_registry_create(&alloc, &reg), GCOMP_OK);
    EXPECT_EQ(gcomp_method_brotli_register(reg), GCOMP_OK);
    EXPECT_EQ(gcomp_method_rle_register(reg), GCOMP_OK);
    EXPECT_EQ(gcomp_method_lzma2_register(reg), GCOMP_OK);
    EXPECT_EQ(gcomp_method_delta_register(reg), GCOMP_OK);
    EXPECT_EQ(gcomp_method_bcj_register(reg), GCOMP_OK);
    EXPECT_EQ(gcomp_method_xz_register(reg), GCOMP_OK);
  }
  ~PeakRegistry() { gcomp_registry_destroy(reg); }
};

struct Setting {
  const char * key;
  const char * str;
  int64_t num;
};

gcomp_options_t * make_options(
    const std::vector<Setting> & settings, uint64_t limit) {
  gcomp_options_t * o = nullptr;
  EXPECT_EQ(gcomp_options_create(&o), GCOMP_OK);
  for (const Setting & s : settings) {
    if (s.str) {
      EXPECT_EQ(gcomp_options_set_string(o, s.key, s.str), GCOMP_OK);
    }
    else if (std::strcmp(s.key, "threads.count") == 0 ||
        std::strcmp(s.key, "xz.block_size") == 0 ||
        std::strcmp(s.key, "xz.dict_size") == 0) {
      EXPECT_EQ(
          gcomp_options_set_uint64(o, s.key, (uint64_t)s.num), GCOMP_OK);
    }
    else {
      EXPECT_EQ(gcomp_options_set_int64(o, s.key, s.num), GCOMP_OK);
    }
  }
  if (limit != 0) {
    EXPECT_EQ(
        gcomp_options_set_uint64(o, "limits.max_memory_bytes", limit),
        GCOMP_OK);
  }
  return o;
}

gcomp_status_t try_create(const char * method,
    const std::vector<Setting> & settings, uint64_t limit) {
  PeakRegistry r;
  gcomp_options_t * o = make_options(settings, limit);
  gcomp_encoder_t * e = nullptr;
  const gcomp_status_t s = gcomp_encoder_create(r.reg, method, o, &e);
  if (s == GCOMP_ERR_LIMIT) {
    // Refused before allocating: nothing but small fixed pieces.
    EXPECT_LT(r.peak.peak, 4096u) << method;
  }
  gcomp_encoder_destroy(e);
  gcomp_options_destroy(o);
  return s;
}

// The smallest limit the encoder is created under.
uint64_t smallest_limit(
    const char * method, const std::vector<Setting> & settings) {
  uint64_t lo = 1, hi = 1u << 30;
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    if (try_create(method, settings, mid) == GCOMP_OK) {
      hi = mid;
    }
    else {
      lo = mid + 1;
    }
  }
  return lo;
}

// Data with many short matches at many distances, and some noise.
std::vector<uint8_t> busy_data(size_t n) {
  std::vector<uint8_t> d(n);
  uint32_t x = 12345;
  for (size_t i = 0; i < n; i++) {
    x = x * 1103515245u + 12345u;
    d[i] = (i & 0x8000) ? (uint8_t)(x >> 24) : (uint8_t)('a' + ((x >> 24) % 7));
  }
  return d;
}

// Encode under the smallest accepted limit and hold the peak to it.
void expect_within_limit(const char * method,
    const std::vector<Setting> & settings, const std::vector<uint8_t> & data) {
  const uint64_t limit = smallest_limit(method, settings);
  ASSERT_GT(limit, 1u) << method << " ignores the limit";
  EXPECT_EQ(try_create(method, settings, limit - 1), GCOMP_ERR_LIMIT);
  PeakRegistry r;
  gcomp_options_t * o = make_options(settings, limit);
  std::vector<uint8_t> out(data.size() * 2 + 65536);
  size_t n = 0;
  EXPECT_EQ(gcomp_encode_buffer(r.reg, method, o, data.data(), data.size(),
                out.data(), out.size(), &n),
      GCOMP_OK)
      << method << " under " << limit;
  // The encoder's own shell is beside what it was asked about.
  EXPECT_LE(r.peak.peak, limit + 4096u) << method;
  gcomp_options_destroy(o);
}

} // namespace

TEST(EncoderMemoryLimit, BrotliHoldsEveryLevelToTheLimit) {
  const std::vector<uint8_t> data = busy_data(600000);
  for (int level = 0; level <= 5; level++) {
    for (int lgwin : {10, 18, 22}) {
      SCOPED_TRACE("level " + std::to_string(level) + " lgwin " +
          std::to_string(lgwin));
      expect_within_limit("brotli",
          {{"brotli.level", nullptr, level}, {"brotli.lgwin", nullptr, lgwin}},
          data);
    }
  }
}

TEST(EncoderMemoryLimit, RleHoldsItsStateToTheLimit) {
  expect_within_limit("rle", {}, busy_data(1000));
}

TEST(EncoderMemoryLimit, XzCountsItsDictionaryAndFilters) {
  const std::vector<uint8_t> data = busy_data(300000);
  for (int preset : {0, 1, 4, 6}) {
    SCOPED_TRACE(preset);
    expect_within_limit("xz", {{"xz.preset", nullptr, preset}}, data);
  }
  expect_within_limit("xz",
      {{"xz.preset", nullptr, 1}, {"xz.filters", "delta:2,x86", 0}}, data);
  expect_within_limit("xz",
      {{"xz.preset", nullptr, 1}, {"xz.block_size", nullptr, 20000}}, data);
  // A larger dictionary needs a larger limit.
  EXPECT_GT(smallest_limit("xz", {{"xz.dict_size", nullptr, 1 << 24}}),
      smallest_limit("xz", {{"xz.dict_size", nullptr, 1 << 20}}) +
          (15u << 20));
}

TEST(EncoderMemoryLimit, XzThreadsStayWithinTheLimit) {
  const std::vector<uint8_t> data = busy_data(1u << 20);
  const std::vector<Setting> settings = {{"xz.preset", nullptr, 1},
      {"xz.block_size", nullptr, 100000}, {"threads.count", nullptr, 4}};
  const uint64_t one = smallest_limit("xz", settings);
  // From a limit that holds no workers to one that holds them all.
  for (uint64_t limit : {one, 2 * one, 3 * one, 4 * one, 8 * one}) {
    SCOPED_TRACE(limit);
    PeakRegistry r;
    gcomp_options_t * o = make_options(settings, limit);
    std::vector<uint8_t> out(data.size() * 2);
    size_t n = 0;
    ASSERT_EQ(gcomp_encode_buffer(r.reg, "xz", o, data.data(), data.size(),
                  out.data(), out.size(), &n),
        GCOMP_OK);
    EXPECT_LE(r.peak.peak, limit + 16384u);
    gcomp_options_destroy(o);
  }
}

// The default settings of every level and preset are not refused.
TEST(EncoderMemoryLimit, DefaultsAreNotRefused) {
  for (int level = 0; level <= 5; level++) {
    EXPECT_EQ(try_create("brotli", {{"brotli.level", nullptr, level}}, 0),
        GCOMP_OK);
  }
  EXPECT_EQ(try_create("rle", {}, 0), GCOMP_OK);
  for (int preset = 0; preset <= 9; preset++) {
    EXPECT_EQ(try_create("xz", {{"xz.preset", nullptr, preset}}, 0), GCOMP_OK)
        << preset;
  }
}
