#pragma once

#include "internal/common.h"

#include <cstddef>

namespace memorable::internal {

AllocationResult allocate_large(std::size_t size) noexcept;
FreeResult free_large(void* ptr) noexcept;
void reset_large_allocator() noexcept;

std::size_t large_mapped_bytes() noexcept;
std::size_t large_bump_offset() noexcept;
std::size_t large_block_count() noexcept;
std::size_t large_free_block_count() noexcept;
bool large_free_list_is_address_ordered() noexcept;
std::size_t large_block_size_from_payload(void* ptr) noexcept;
std::size_t large_payload_capacity_from_payload(void* ptr) noexcept;
bool large_block_is_free_from_payload(void* ptr) noexcept;
std::size_t large_free_payload_bytes() noexcept;
std::size_t large_largest_free_payload_bytes() noexcept;

}  // namespace memorable::internal
