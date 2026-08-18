#pragma once

#include "internal/common.h"

#include <cstddef>

namespace memorable::internal {

AllocationResult allocate_small(std::size_t size) noexcept;
FreeResult free_small(void* ptr) noexcept;
void reset_small_allocator() noexcept;

bool refill_small_class(std::size_t class_index) noexcept;
std::size_t small_free_block_count(std::size_t class_index) noexcept;
std::size_t small_slab_count(std::size_t class_index) noexcept;
std::size_t small_mapped_bytes() noexcept;
std::size_t small_free_payload_bytes() noexcept;
std::size_t small_largest_free_payload_bytes() noexcept;

}  // namespace memorable::internal
