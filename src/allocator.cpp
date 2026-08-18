#include "memorable/allocator.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <limits>
#include <mutex>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace {

constexpr std::size_t kAlignment = 16;
constexpr std::size_t kInitialArenaSize = 64 * 1024 * 1024;
constexpr std::size_t kMinSmallSizeClass = memorable::kSmallSizeClasses.front();
constexpr std::size_t kMaxSmallSizeClass = memorable::kSmallSizeClasses.back();

struct BumpArena {
  std::byte* base = nullptr;
  std::size_t size = 0;
  std::size_t offset = 0;
  std::size_t requested_bytes = 0;
  std::size_t allocation_count = 0;
};

BumpArena g_arena;
std::mutex g_allocator_mutex;

std::size_t align_up(std::size_t value, std::size_t alignment) noexcept {
  const std::size_t mask = alignment - 1;
  if (value > std::numeric_limits<std::size_t>::max() - mask) {
    return 0;
  }
  return (value + mask) & ~mask;
}

std::size_t next_power_of_two(std::size_t value) noexcept {
  if (value <= 1) {
    return 1;
  }

  value -= 1;
  for (std::size_t shift = 1; shift < sizeof(std::size_t) * CHAR_BIT; shift <<= 1) {
    value |= value >> shift;
  }
  return value + 1;
}

std::size_t log2_power_of_two(std::size_t value) noexcept {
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

void* os_reserve(std::size_t size) noexcept {
#if defined(_WIN32)
  return VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
  constexpr int kAnonymousMapping =
#if defined(MAP_ANON)
      MAP_ANON;
#else
      MAP_ANONYMOUS;
#endif
  void* memory = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | kAnonymousMapping, -1, 0);
  return memory == MAP_FAILED ? nullptr : memory;
#endif
}

void os_release(void* ptr, std::size_t size) noexcept {
  if (ptr == nullptr || size == 0) {
    return;
  }

#if defined(_WIN32)
  (void)size;
  VirtualFree(ptr, 0, MEM_RELEASE);
#else
  munmap(ptr, size);
#endif
}

bool ensure_arena() noexcept {
  if (g_arena.base != nullptr) {
    return true;
  }

  void* memory = os_reserve(kInitialArenaSize);
  if (memory == nullptr) {
    return false;
  }

  g_arena.base = static_cast<std::byte*>(memory);
  g_arena.size = kInitialArenaSize;
  g_arena.offset = 0;
  g_arena.requested_bytes = 0;
  g_arena.allocation_count = 0;
  return true;
}

}  // namespace

extern "C" void* my_malloc(std::size_t size) noexcept {
  if (size == 0) {
    return nullptr;
  }

  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  if (!ensure_arena()) {
    return nullptr;
  }

  const std::size_t aligned_offset = align_up(g_arena.offset, kAlignment);
  const std::size_t aligned_size = align_up(size, kAlignment);
  if (aligned_offset == 0 && g_arena.offset != 0) {
    return nullptr;
  }
  if (aligned_size == 0) {
    return nullptr;
  }
  if (aligned_offset > g_arena.size || aligned_size > g_arena.size - aligned_offset) {
    return nullptr;
  }

  void* result = g_arena.base + aligned_offset;
  g_arena.offset = aligned_offset + aligned_size;
  g_arena.requested_bytes += size;
  g_arena.allocation_count += 1;
  return result;
}

extern "C" void my_free(void* ptr) noexcept {
  (void)ptr;
}

namespace memorable {

std::size_t my_small_size_class_index(std::size_t size) noexcept {
  if (size == 0 || size > kMaxSmallSizeClass) {
    return kInvalidSizeClass;
  }

  const std::size_t effective_size = std::max(size, kMinSmallSizeClass);
  const std::size_t rounded_size = next_power_of_two(effective_size);
  return log2_power_of_two(rounded_size) - log2_power_of_two(kMinSmallSizeClass);
}

std::size_t my_small_size_class_block_size(std::size_t class_index) noexcept {
  if (class_index >= kSmallSizeClassCount) {
    return 0;
  }
  return kSmallSizeClasses[class_index];
}

AllocatorStats my_allocator_stats() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return AllocatorStats{
      g_arena.size,
      g_arena.offset,
      g_arena.requested_bytes,
      g_arena.allocation_count,
  };
}

void my_allocator_reset_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  os_release(g_arena.base, g_arena.size);
  g_arena = BumpArena{};
}

}  // namespace memorable
