#include "memorable/allocator.h"

#include "internal/common.h"
#include "internal/large_allocator.h"
#include "internal/small_allocator.h"

#include <algorithm>
#include <mutex>

namespace {

struct AccountingStats {
  std::size_t requested_bytes = 0;
  std::size_t allocation_count = 0;
  std::size_t active_requested_bytes = 0;
  std::size_t active_payload_bytes = 0;
  std::size_t peak_active_requested_bytes = 0;
  std::size_t peak_active_payload_bytes = 0;
  std::size_t active_allocation_count = 0;
};

AccountingStats g_accounting;
std::mutex g_allocator_mutex;

void record_allocation(std::size_t requested_size, std::size_t payload_size) noexcept {
  g_accounting.requested_bytes += requested_size;
  g_accounting.allocation_count += 1;
  g_accounting.active_requested_bytes += requested_size;
  g_accounting.active_payload_bytes += payload_size;
  g_accounting.active_allocation_count += 1;
  g_accounting.peak_active_requested_bytes =
      std::max(g_accounting.peak_active_requested_bytes, g_accounting.active_requested_bytes);
  g_accounting.peak_active_payload_bytes =
      std::max(g_accounting.peak_active_payload_bytes, g_accounting.active_payload_bytes);
}

void record_free(std::size_t requested_size, std::size_t payload_size) noexcept {
  g_accounting.active_requested_bytes -= requested_size;
  g_accounting.active_payload_bytes -= payload_size;
  g_accounting.active_allocation_count -= 1;
}

}  // namespace

extern "C" void* my_malloc(std::size_t size) noexcept {
  if (size == 0) {
    return nullptr;
  }

  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  memorable::internal::AllocationResult allocation =
      size <= memorable::internal::kMaxSmallSizeClass
          ? memorable::internal::allocate_small(size)
          : memorable::internal::allocate_large(size);

  if (allocation.ptr != nullptr) {
    record_allocation(allocation.requested_size, allocation.payload_size);
  }
  return allocation.ptr;
}

extern "C" void my_free(void* ptr) noexcept {
  if (ptr == nullptr) {
    return;
  }

  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  memorable::internal::FreeResult released = memorable::internal::free_small(ptr);
  if (!released.freed) {
    released = memorable::internal::free_large(ptr);
  }

  if (released.freed) {
    record_free(released.requested_size, released.payload_size);
  }
}

namespace memorable {

std::size_t my_small_size_class_index(std::size_t size) noexcept {
  return internal::small_size_class_index(size);
}

std::size_t my_small_size_class_block_size(std::size_t class_index) noexcept {
  return internal::small_size_class_block_size(class_index);
}

bool my_allocator_refill_small_class_for_testing(std::size_t class_index) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::refill_small_class(class_index);
}

std::size_t my_allocator_small_free_block_count_for_testing(std::size_t class_index) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::small_free_block_count(class_index);
}

std::size_t my_allocator_small_slab_count_for_testing(std::size_t class_index) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::small_slab_count(class_index);
}

std::size_t my_allocator_large_block_count_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::large_block_count();
}

std::size_t my_allocator_large_free_block_count_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::large_free_block_count();
}

bool my_allocator_large_free_list_is_address_ordered_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::large_free_list_is_address_ordered();
}

std::size_t my_allocator_large_block_size_for_testing(void* ptr) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::large_block_size_from_payload(ptr);
}

std::size_t my_allocator_large_payload_capacity_for_testing(void* ptr) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::large_payload_capacity_from_payload(ptr);
}

bool my_allocator_large_block_is_free_for_testing(void* ptr) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return internal::large_block_is_free_from_payload(ptr);
}

AllocatorStats my_allocator_stats() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  const std::size_t free_payload_bytes =
      internal::small_free_payload_bytes() + internal::large_free_payload_bytes();
  const std::size_t largest_free_payload_bytes =
      std::max(internal::small_largest_free_payload_bytes(),
               internal::large_largest_free_payload_bytes());

  return AllocatorStats{
      internal::large_mapped_bytes() + internal::small_mapped_bytes(),
      internal::large_bump_offset(),
      g_accounting.requested_bytes,
      g_accounting.allocation_count,
      g_accounting.active_requested_bytes,
      g_accounting.active_payload_bytes,
      g_accounting.peak_active_requested_bytes,
      g_accounting.peak_active_payload_bytes,
      g_accounting.active_allocation_count,
      free_payload_bytes,
      largest_free_payload_bytes,
  };
}

void my_allocator_reset_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  internal::reset_large_allocator();
  internal::reset_small_allocator();
  g_accounting = AccountingStats{};
}

}  // namespace memorable
