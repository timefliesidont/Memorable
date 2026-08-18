#pragma once

#include <array>
#include <cstddef>
#include <limits>

extern "C" {

void* my_malloc(std::size_t size) noexcept;
void my_free(void* ptr) noexcept;

}

namespace memorable {

constexpr std::size_t kSmallSizeClassCount = 8;
constexpr std::size_t kInvalidSizeClass = std::numeric_limits<std::size_t>::max();
constexpr std::array<std::size_t, kSmallSizeClassCount> kSmallSizeClasses = {
    16,
    32,
    64,
    128,
    256,
    512,
    1024,
    2048,
};

struct AllocatorStats {
  std::size_t mapped_bytes;
  std::size_t bump_offset;
  std::size_t requested_bytes;
  std::size_t allocation_count;
  std::size_t active_requested_bytes;
  std::size_t active_payload_bytes;
  std::size_t peak_active_requested_bytes;
  std::size_t peak_active_payload_bytes;
  std::size_t active_allocation_count;
  std::size_t free_payload_bytes;
  std::size_t largest_free_payload_bytes;
};

std::size_t my_small_size_class_index(std::size_t size) noexcept;
std::size_t my_small_size_class_block_size(std::size_t class_index) noexcept;
bool my_allocator_refill_small_class_for_testing(std::size_t class_index) noexcept;
std::size_t my_allocator_small_free_block_count_for_testing(std::size_t class_index) noexcept;
std::size_t my_allocator_small_slab_count_for_testing(std::size_t class_index) noexcept;
std::size_t my_allocator_large_block_count_for_testing() noexcept;
std::size_t my_allocator_large_free_block_count_for_testing() noexcept;
bool my_allocator_large_free_list_is_address_ordered_for_testing() noexcept;
std::size_t my_allocator_large_block_size_for_testing(void* ptr) noexcept;
std::size_t my_allocator_large_payload_capacity_for_testing(void* ptr) noexcept;
bool my_allocator_large_block_is_free_for_testing(void* ptr) noexcept;
AllocatorStats my_allocator_stats() noexcept;
void my_allocator_reset_for_testing() noexcept;

}  // namespace memorable
