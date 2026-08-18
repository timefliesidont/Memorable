#include "memorable/allocator.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace {

bool is_aligned(void* ptr, std::size_t alignment) {
  return reinterpret_cast<std::uintptr_t>(ptr) % alignment == 0;
}

}  // namespace

TEST_CASE("my_malloc returns writable 16-byte aligned memory") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t kSize = 257;
  void* ptr = my_malloc(kSize);

  REQUIRE(ptr != nullptr);
  REQUIRE(is_aligned(ptr, 16));

  std::memset(ptr, 0xAB, kSize);
  auto* bytes = static_cast<unsigned char*>(ptr);
  for (std::size_t i = 0; i < kSize; ++i) {
    REQUIRE(bytes[i] == 0xAB);
  }

  my_free(ptr);
}

TEST_CASE("my_malloc returns distinct bump allocations") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(32);
  void* second = my_malloc(32);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(first != second);
  REQUIRE(static_cast<std::byte*>(second) > static_cast<std::byte*>(first));
}

TEST_CASE("my_free is a no-op in the baseline bump allocator") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(64);
  my_free(first);
  void* second = my_malloc(64);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(first != second);
}

TEST_CASE("zero-size allocation returns nullptr") {
  memorable::my_allocator_reset_for_testing();

  REQUIRE(my_malloc(0) == nullptr);
}

TEST_CASE("allocator stats expose baseline arena behavior") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t kAllocations = 128;
  std::vector<void*> ptrs;
  ptrs.reserve(kAllocations);

  for (std::size_t i = 0; i < kAllocations; ++i) {
    ptrs.push_back(my_malloc(24));
    REQUIRE(ptrs.back() != nullptr);
  }

  const memorable::AllocatorStats stats = memorable::my_allocator_stats();
  REQUIRE(stats.mapped_bytes == 64 * 1024 * 1024);
  REQUIRE(stats.allocation_count == kAllocations);
  REQUIRE(stats.requested_bytes == kAllocations * 24);
  REQUIRE(stats.bump_offset >= kAllocations * 24);
}

TEST_CASE("small size-class lookup maps requests to doubling classes") {
  constexpr std::array<std::pair<std::size_t, std::size_t>, 17> cases = {{
      {1, 0},
      {15, 0},
      {16, 0},
      {17, 1},
      {32, 1},
      {33, 2},
      {64, 2},
      {65, 3},
      {128, 3},
      {129, 4},
      {256, 4},
      {257, 5},
      {512, 5},
      {513, 6},
      {1024, 6},
      {1025, 7},
      {2048, 7},
  }};

  for (const auto& [request_size, expected_index] : cases) {
    REQUIRE(memorable::my_small_size_class_index(request_size) == expected_index);
    REQUIRE(memorable::my_small_size_class_block_size(expected_index) >= request_size);
  }
}

TEST_CASE("small size-class lookup rejects zero and large-object requests") {
  REQUIRE(memorable::my_small_size_class_index(0) == memorable::kInvalidSizeClass);
  REQUIRE(memorable::my_small_size_class_index(2049) == memorable::kInvalidSizeClass);
  REQUIRE(memorable::my_small_size_class_index(1 << 20) == memorable::kInvalidSizeClass);
}

TEST_CASE("small size-class block sizes are the expected allocator contract") {
  constexpr std::array<std::size_t, memorable::kSmallSizeClassCount> expected = {
      16,
      32,
      64,
      128,
      256,
      512,
      1024,
      2048,
  };

  for (std::size_t i = 0; i < expected.size(); ++i) {
    REQUIRE(memorable::my_small_size_class_block_size(i) == expected[i]);
  }
  REQUIRE(memorable::my_small_size_class_block_size(expected.size()) == 0);
}

TEST_CASE("small slab refill populates one free list without affecting other classes") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t class_index = 2;
  REQUIRE(memorable::my_allocator_refill_small_class_for_testing(class_index));

  REQUIRE(memorable::my_allocator_small_slab_count_for_testing(class_index) == 1);
  REQUIRE(memorable::my_allocator_small_free_block_count_for_testing(class_index) > 0);

  for (std::size_t i = 0; i < memorable::kSmallSizeClassCount; ++i) {
    if (i == class_index) {
      continue;
    }
    REQUIRE(memorable::my_allocator_small_slab_count_for_testing(i) == 0);
    REQUIRE(memorable::my_allocator_small_free_block_count_for_testing(i) == 0);
  }
}

TEST_CASE("small slab refill can populate every size class") {
  memorable::my_allocator_reset_for_testing();

  for (std::size_t i = 0; i < memorable::kSmallSizeClassCount; ++i) {
    REQUIRE(memorable::my_allocator_refill_small_class_for_testing(i));
    REQUIRE(memorable::my_allocator_small_slab_count_for_testing(i) == 1);
    REQUIRE(memorable::my_allocator_small_free_block_count_for_testing(i) > 0);
  }
}

TEST_CASE("small slab refill appends capacity for a class") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t class_index = 7;
  REQUIRE(memorable::my_allocator_refill_small_class_for_testing(class_index));

  const std::size_t first_count =
      memorable::my_allocator_small_free_block_count_for_testing(class_index);
  REQUIRE(first_count > 0);

  REQUIRE(memorable::my_allocator_refill_small_class_for_testing(class_index));

  REQUIRE(memorable::my_allocator_small_slab_count_for_testing(class_index) == 2);
  REQUIRE(memorable::my_allocator_small_free_block_count_for_testing(class_index) ==
          first_count * 2);
}

TEST_CASE("small slab refill rejects invalid classes") {
  memorable::my_allocator_reset_for_testing();

  REQUIRE_FALSE(
      memorable::my_allocator_refill_small_class_for_testing(memorable::kSmallSizeClassCount));
  REQUIRE(memorable::my_allocator_small_slab_count_for_testing(memorable::kSmallSizeClassCount) ==
          0);
  REQUIRE(memorable::my_allocator_small_free_block_count_for_testing(
              memorable::kSmallSizeClassCount) == 0);
}
