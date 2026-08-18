#pragma once

#include "memorable/allocator.h"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace memorable::internal {

constexpr std::size_t kAlignment = 16;
constexpr std::size_t kInitialArenaSize = 64 * 1024 * 1024;
constexpr std::size_t kSmallSlabSize = 1024 * 1024;
constexpr std::size_t kSmallHeaderOffset = 8;
constexpr std::size_t kSmallUserOffset = 16;
constexpr std::size_t kMinSmallSizeClass = memorable::kSmallSizeClasses.front();
constexpr std::size_t kMaxSmallSizeClass = memorable::kSmallSizeClasses.back();
constexpr std::size_t kLargeAllocatedFlag = 1;
constexpr std::size_t kMinLargePayloadSize = 16;
static_assert(kSmallUserOffset == kSmallHeaderOffset + sizeof(std::uint64_t));

struct AllocationResult {
  void* ptr = nullptr;
  std::size_t requested_size = 0;
  std::size_t payload_size = 0;
};

struct FreeResult {
  bool freed = false;
  std::size_t requested_size = 0;
  std::size_t payload_size = 0;
};

inline std::size_t align_up(std::size_t value, std::size_t alignment) noexcept {
  const std::size_t mask = alignment - 1;
  if (value > std::numeric_limits<std::size_t>::max() - mask) {
    return 0;
  }
  return (value + mask) & ~mask;
}

inline std::size_t next_power_of_two(std::size_t value) noexcept {
  if (value <= 1) {
    return 1;
  }

  value -= 1;
  for (std::size_t shift = 1; shift < sizeof(std::size_t) * CHAR_BIT; shift <<= 1) {
    value |= value >> shift;
  }
  return value + 1;
}

inline std::size_t log2_power_of_two(std::size_t value) noexcept {
#if defined(__clang__) || defined(__GNUC__)
  return static_cast<std::size_t>(sizeof(unsigned long long) * CHAR_BIT - 1 -
                                  __builtin_clzll(static_cast<unsigned long long>(value)));
#else
  std::size_t result = 0;
  while (value > 1) {
    value >>= 1;
    result += 1;
  }
  return result;
#endif
}

inline std::size_t small_size_class_index(std::size_t size) noexcept {
  if (size == 0 || size > kMaxSmallSizeClass) {
    return memorable::kInvalidSizeClass;
  }

  const std::size_t effective_size = std::max(size, kMinSmallSizeClass);
  const std::size_t rounded_size = next_power_of_two(effective_size);
  return log2_power_of_two(rounded_size) - log2_power_of_two(kMinSmallSizeClass);
}

inline std::size_t small_size_class_block_size(std::size_t class_index) noexcept {
  if (class_index >= memorable::kSmallSizeClassCount) {
    return 0;
  }
  return memorable::kSmallSizeClasses[class_index];
}

}  // namespace memorable::internal
