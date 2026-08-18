#include "memorable/allocator.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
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
