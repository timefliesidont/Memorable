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

struct LiveAllocation {
  void* ptr;
  std::size_t size;
  unsigned char pattern;
};

std::uint32_t next_value(std::uint32_t& state) {
  state = state * 1664525u + 1013904223u;
  return state;
}

void fill_allocation(const LiveAllocation& allocation) {
  std::memset(allocation.ptr, allocation.pattern, allocation.size);
}

void require_allocation_pattern(const LiveAllocation& allocation) {
  const auto* bytes = static_cast<const unsigned char*>(allocation.ptr);
  for (std::size_t i = 0; i < allocation.size; ++i) {
    REQUIRE(bytes[i] == allocation.pattern);
  }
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

TEST_CASE("my_malloc returns distinct live small allocations") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(32);
  void* second = my_malloc(32);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(first != second);
}

TEST_CASE("large allocations reuse an exact-fit freed block") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(4096);
  my_free(first);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);

  void* second = my_malloc(4096);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(first == second);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 0);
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
    ptrs.push_back(my_malloc(4096));
    REQUIRE(ptrs.back() != nullptr);
  }

  const memorable::AllocatorStats stats = memorable::my_allocator_stats();
  REQUIRE(stats.mapped_bytes == 64 * 1024 * 1024);
  REQUIRE(stats.allocation_count == kAllocations);
  REQUIRE(stats.requested_bytes == kAllocations * 4096);
  REQUIRE(stats.bump_offset >= kAllocations * 4096);
  REQUIRE(stats.active_allocation_count == kAllocations);
  REQUIRE(stats.active_requested_bytes == kAllocations * 4096);
  REQUIRE(stats.active_payload_bytes >= stats.active_requested_bytes);
  REQUIRE(stats.peak_active_requested_bytes == stats.active_requested_bytes);
  REQUIRE(stats.peak_active_payload_bytes == stats.active_payload_bytes);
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

TEST_CASE("my_malloc routes small allocations through size-class slabs") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t request_size = 24;
  constexpr std::size_t class_index = 1;

  void* ptr = my_malloc(request_size);
  REQUIRE(ptr != nullptr);
  REQUIRE(is_aligned(ptr, 16));

  std::memset(ptr, 0xCD, request_size);
  REQUIRE(memorable::my_allocator_small_slab_count_for_testing(class_index) == 1);
  REQUIRE(memorable::my_allocator_small_free_block_count_for_testing(class_index) > 0);

  const memorable::AllocatorStats stats = memorable::my_allocator_stats();
  REQUIRE(stats.allocation_count == 1);
  REQUIRE(stats.requested_bytes == request_size);
  REQUIRE(stats.mapped_bytes == 1024 * 1024);
}

TEST_CASE("my_free returns small allocations to the owning class") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t request_size = 24;
  constexpr std::size_t class_index = 1;

  void* ptr = my_malloc(request_size);
  REQUIRE(ptr != nullptr);
  const std::size_t free_after_alloc =
      memorable::my_allocator_small_free_block_count_for_testing(class_index);

  my_free(ptr);

  REQUIRE(memorable::my_allocator_small_free_block_count_for_testing(class_index) ==
          free_after_alloc + 1);
}

TEST_CASE("stats track small allocation live bytes and internal fragmentation") {
  memorable::my_allocator_reset_for_testing();

  void* ptr = my_malloc(24);
  REQUIRE(ptr != nullptr);

  memorable::AllocatorStats stats = memorable::my_allocator_stats();
  REQUIRE(stats.active_allocation_count == 1);
  REQUIRE(stats.active_requested_bytes == 24);
  REQUIRE(stats.active_payload_bytes == 32);
  REQUIRE(stats.peak_active_requested_bytes == 24);
  REQUIRE(stats.peak_active_payload_bytes == 32);

  my_free(ptr);

  stats = memorable::my_allocator_stats();
  REQUIRE(stats.active_allocation_count == 0);
  REQUIRE(stats.active_requested_bytes == 0);
  REQUIRE(stats.active_payload_bytes == 0);
  REQUIRE(stats.peak_active_requested_bytes == 24);
  REQUIRE(stats.peak_active_payload_bytes == 32);
  REQUIRE(stats.free_payload_bytes >= 32);
  REQUIRE(stats.largest_free_payload_bytes >= 32);
}

TEST_CASE("small free-list reuses the most recently freed block") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(64);
  REQUIRE(first != nullptr);
  my_free(first);

  void* second = my_malloc(64);
  REQUIRE(second == first);
}

TEST_CASE("small allocation reuse stays within size classes") {
  memorable::my_allocator_reset_for_testing();

  void* small = my_malloc(24);
  void* larger = my_malloc(200);
  REQUIRE(small != nullptr);
  REQUIRE(larger != nullptr);

  my_free(small);
  my_free(larger);

  REQUIRE(my_malloc(24) == small);
  REQUIRE(my_malloc(200) == larger);
}

TEST_CASE("small allocations are writable across every size class boundary") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::array<std::size_t, memorable::kSmallSizeClassCount> request_sizes = {
      16,
      32,
      64,
      128,
      256,
      512,
      1024,
      2048,
  };

  std::vector<LiveAllocation> allocations;
  allocations.reserve(request_sizes.size());

  for (std::size_t i = 0; i < request_sizes.size(); ++i) {
    void* ptr = my_malloc(request_sizes[i]);
    REQUIRE(ptr != nullptr);
    REQUIRE(is_aligned(ptr, 16));

    LiveAllocation allocation{ptr, request_sizes[i], static_cast<unsigned char>(0x30 + i)};
    fill_allocation(allocation);
    allocations.push_back(allocation);
  }

  for (const LiveAllocation& allocation : allocations) {
    require_allocation_pattern(allocation);
  }
  for (const LiveAllocation& allocation : allocations) {
    my_free(allocation.ptr);
  }
}

TEST_CASE("small allocation churn preserves live payloads under deterministic stress") {
  memorable::my_allocator_reset_for_testing();

  std::uint32_t generator = 0xC0FFEEu;
  std::vector<LiveAllocation> live;
  live.reserve(256);

  for (std::size_t op = 0; op < 2000; ++op) {
    const bool should_allocate =
        live.empty() || live.size() < 64 || (next_value(generator) % 3 != 0);

    if (should_allocate) {
      const std::size_t size = (next_value(generator) % 2048) + 1;
      void* ptr = my_malloc(size);
      REQUIRE(ptr != nullptr);
      REQUIRE(is_aligned(ptr, 16));

      LiveAllocation allocation{
          ptr,
          size,
          static_cast<unsigned char>((next_value(generator) % 251) + 1),
      };
      fill_allocation(allocation);
      live.push_back(allocation);
      continue;
    }

    const std::size_t index = next_value(generator) % live.size();
    require_allocation_pattern(live[index]);
    my_free(live[index].ptr);
    live[index] = live.back();
    live.pop_back();
  }

  for (const LiveAllocation& allocation : live) {
    require_allocation_pattern(allocation);
    my_free(allocation.ptr);
  }
}

TEST_CASE("small allocation stress refills a size class when one slab is exhausted") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t request_size = 2048;
  constexpr std::size_t class_index = 7;

  REQUIRE(memorable::my_allocator_refill_small_class_for_testing(class_index));
  const std::size_t first_slab_capacity =
      memorable::my_allocator_small_free_block_count_for_testing(class_index);
  REQUIRE(first_slab_capacity > 0);

  memorable::my_allocator_reset_for_testing();

  std::vector<void*> allocations;
  allocations.reserve(first_slab_capacity + 1);
  for (std::size_t i = 0; i < first_slab_capacity + 1; ++i) {
    void* ptr = my_malloc(request_size);
    REQUIRE(ptr != nullptr);
    REQUIRE(is_aligned(ptr, 16));
    allocations.push_back(ptr);
  }

  REQUIRE(memorable::my_allocator_small_slab_count_for_testing(class_index) == 2);

  for (void* ptr : allocations) {
    my_free(ptr);
  }
}

TEST_CASE("large allocations use aligned boundary-tagged blocks") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t request_size = 4097;
  void* ptr = my_malloc(request_size);

  REQUIRE(ptr != nullptr);
  REQUIRE(is_aligned(ptr, 16));
  std::memset(ptr, 0xEF, request_size);

  const std::size_t block_size = memorable::my_allocator_large_block_size_for_testing(ptr);
  REQUIRE(block_size > request_size);
  REQUIRE(block_size % 16 == 0);
  REQUIRE_FALSE(memorable::my_allocator_large_block_is_free_for_testing(ptr));
  REQUIRE(memorable::my_allocator_large_block_count_for_testing() == 1);

  const memorable::AllocatorStats stats = memorable::my_allocator_stats();
  REQUIRE(stats.bump_offset == block_size);
  REQUIRE(stats.requested_bytes == request_size);
  REQUIRE(stats.allocation_count == 1);
}

TEST_CASE("free marks a large boundary-tagged block as free") {
  memorable::my_allocator_reset_for_testing();

  void* ptr = my_malloc(8192);
  REQUIRE(ptr != nullptr);
  REQUIRE_FALSE(memorable::my_allocator_large_block_is_free_for_testing(ptr));

  my_free(ptr);

  REQUIRE(memorable::my_allocator_large_block_is_free_for_testing(ptr));
  REQUIRE(memorable::my_allocator_large_block_count_for_testing() == 1);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);
}

TEST_CASE("large block metadata is isolated from small allocations") {
  memorable::my_allocator_reset_for_testing();

  void* small = my_malloc(128);
  void* large = my_malloc(4096);

  REQUIRE(small != nullptr);
  REQUIRE(large != nullptr);
  REQUIRE(memorable::my_allocator_large_block_size_for_testing(small) == 0);
  REQUIRE(memorable::my_allocator_large_block_size_for_testing(large) > 4096);
}

TEST_CASE("large free list remains address ordered regardless of free order") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(4096);
  void* second = my_malloc(4096);
  void* third = my_malloc(4096);
  void* fourth = my_malloc(4096);
  void* fifth = my_malloc(4096);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(third != nullptr);
  REQUIRE(fourth != nullptr);
  REQUIRE(fifth != nullptr);

  my_free(fifth);
  my_free(first);
  my_free(third);

  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 3);
  REQUIRE(memorable::my_allocator_large_free_list_is_address_ordered_for_testing());
}

TEST_CASE("large allocation splits an oversized free block for reuse") {
  memorable::my_allocator_reset_for_testing();

  void* large = my_malloc(16 * 1024);
  REQUIRE(large != nullptr);
  const std::size_t original_block_size = memorable::my_allocator_large_block_size_for_testing(large);

  my_free(large);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);

  void* smaller = my_malloc(4096);

  REQUIRE(smaller == large);
  REQUIRE(memorable::my_allocator_large_block_size_for_testing(smaller) < original_block_size);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);
  REQUIRE(memorable::my_allocator_large_block_count_for_testing() == 2);
  REQUIRE(memorable::my_allocator_large_free_list_is_address_ordered_for_testing());
}

TEST_CASE("stats track large allocation live and free payload capacity") {
  memorable::my_allocator_reset_for_testing();

  constexpr std::size_t request_size = 4097;
  void* ptr = my_malloc(request_size);
  REQUIRE(ptr != nullptr);

  const std::size_t payload_capacity =
      memorable::my_allocator_large_payload_capacity_for_testing(ptr);
  memorable::AllocatorStats stats = memorable::my_allocator_stats();
  REQUIRE(stats.active_allocation_count == 1);
  REQUIRE(stats.active_requested_bytes == request_size);
  REQUIRE(stats.active_payload_bytes == payload_capacity);
  REQUIRE(stats.active_payload_bytes > stats.active_requested_bytes);

  my_free(ptr);

  stats = memorable::my_allocator_stats();
  REQUIRE(stats.active_allocation_count == 0);
  REQUIRE(stats.active_requested_bytes == 0);
  REQUIRE(stats.active_payload_bytes == 0);
  REQUIRE(stats.free_payload_bytes >= payload_capacity);
  REQUIRE(stats.largest_free_payload_bytes >= payload_capacity);
}

TEST_CASE("large free coalesces with the right neighbor") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(4096);
  void* second = my_malloc(4096);
  void* guard = my_malloc(4096);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(guard != nullptr);

  my_free(second);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);

  my_free(first);

  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);
  REQUIRE(memorable::my_allocator_large_block_count_for_testing() == 2);
  REQUIRE(memorable::my_allocator_large_free_list_is_address_ordered_for_testing());

  void* combined = my_malloc(8192);
  REQUIRE(combined == first);
  REQUIRE(memorable::my_allocator_large_payload_capacity_for_testing(combined) >= 8192);
}

TEST_CASE("large free coalesces with the left neighbor") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(4096);
  void* second = my_malloc(4096);
  void* guard = my_malloc(4096);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(guard != nullptr);

  my_free(first);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);

  my_free(second);

  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);
  REQUIRE(memorable::my_allocator_large_block_count_for_testing() == 2);
  REQUIRE(memorable::my_allocator_large_free_list_is_address_ordered_for_testing());

  void* combined = my_malloc(8192);
  REQUIRE(combined == first);
  REQUIRE(memorable::my_allocator_large_payload_capacity_for_testing(combined) >= 8192);
}

TEST_CASE("large free coalesces with both neighbors") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(4096);
  void* second = my_malloc(4096);
  void* third = my_malloc(4096);
  void* guard = my_malloc(4096);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(third != nullptr);
  REQUIRE(guard != nullptr);

  my_free(first);
  my_free(third);
  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 2);

  my_free(second);

  REQUIRE(memorable::my_allocator_large_free_block_count_for_testing() == 1);
  REQUIRE(memorable::my_allocator_large_block_count_for_testing() == 2);
  REQUIRE(memorable::my_allocator_large_free_list_is_address_ordered_for_testing());

  void* combined = my_malloc(12 * 1024);
  REQUIRE(combined == first);
  REQUIRE(memorable::my_allocator_large_payload_capacity_for_testing(combined) >= 12 * 1024);
}

TEST_CASE("stats report largest coalesced free payload") {
  memorable::my_allocator_reset_for_testing();

  void* first = my_malloc(4096);
  void* second = my_malloc(4096);
  void* third = my_malloc(4096);
  void* guard = my_malloc(4096);

  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  REQUIRE(third != nullptr);
  REQUIRE(guard != nullptr);

  my_free(first);
  my_free(second);
  my_free(third);

  const memorable::AllocatorStats stats = memorable::my_allocator_stats();
  REQUIRE(stats.free_payload_bytes >= 12 * 1024);
  REQUIRE(stats.largest_free_payload_bytes >= 12 * 1024);
  REQUIRE(stats.active_allocation_count == 1);
}
