#pragma once

#include <cstddef>

extern "C" {

void* my_malloc(std::size_t size) noexcept;
void my_free(void* ptr) noexcept;

}

namespace memorable {

struct AllocatorStats {
  std::size_t mapped_bytes;
  std::size_t bump_offset;
  std::size_t requested_bytes;
  std::size_t allocation_count;
};

AllocatorStats my_allocator_stats() noexcept;
void my_allocator_reset_for_testing() noexcept;

}  // namespace memorable
