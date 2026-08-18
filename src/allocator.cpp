#include "memorable/allocator.h"

#include <algorithm>
#include <array>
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
constexpr std::size_t kSmallSlabSize = 1024 * 1024;
constexpr std::size_t kSmallHeaderOffset = 8;
constexpr std::size_t kSmallUserOffset = 16;
constexpr std::size_t kMinSmallSizeClass = memorable::kSmallSizeClasses.front();
constexpr std::size_t kMaxSmallSizeClass = memorable::kSmallSizeClasses.back();
static_assert(kSmallUserOffset == kSmallHeaderOffset + sizeof(std::uint64_t));

struct BumpArena {
  std::byte* base = nullptr;
  std::size_t size = 0;
  std::size_t offset = 0;
  std::size_t requested_bytes = 0;
  std::size_t allocation_count = 0;
};

struct FreeSlot {
  FreeSlot* next;
};

struct SmallSlabHeader {
  SmallSlabHeader* next;
  std::size_t class_index;
  std::size_t slot_count;
};

struct SmallClassState {
  FreeSlot* free_list = nullptr;
  SmallSlabHeader* slabs = nullptr;
  std::size_t free_count = 0;
  std::size_t slab_count = 0;
};

struct SmallOwner {
  SmallSlabHeader* slab = nullptr;
  std::uintptr_t slot_address = 0;
};

BumpArena g_arena;
std::array<SmallClassState, memorable::kSmallSizeClassCount> g_small_classes;
std::mutex g_allocator_mutex;

void* os_reserve(std::size_t size) noexcept;
void os_release(void* ptr, std::size_t size) noexcept;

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

std::size_t small_slot_size(std::size_t class_index) noexcept {
  return align_up(kSmallUserOffset + memorable::kSmallSizeClasses[class_index], kAlignment);
}

std::uintptr_t small_slab_slot_start(SmallSlabHeader* slab) noexcept {
  const std::uintptr_t raw_slot_start = reinterpret_cast<std::uintptr_t>(slab) + sizeof(SmallSlabHeader);
  return align_up(raw_slot_start, kAlignment);
}

SmallOwner find_small_owner(void* ptr) noexcept {
  if (ptr == nullptr) {
    return {};
  }

  const std::uintptr_t user_address = reinterpret_cast<std::uintptr_t>(ptr);
  if (user_address < kSmallUserOffset) {
    return {};
  }

  const std::uintptr_t slot_address = user_address - kSmallUserOffset;
  for (SmallClassState& state : g_small_classes) {
    for (SmallSlabHeader* slab = state.slabs; slab != nullptr; slab = slab->next) {
      const std::uintptr_t slab_start = reinterpret_cast<std::uintptr_t>(slab);
      const std::uintptr_t slab_end = slab_start + kSmallSlabSize;
      if (slot_address < slab_start || slot_address >= slab_end) {
        continue;
      }

      const std::uintptr_t slot_start = small_slab_slot_start(slab);
      const std::size_t slot_size = small_slot_size(slab->class_index);
      if (slot_address < slot_start || slot_address + slot_size > slab_end) {
        return {};
      }
      if ((slot_address - slot_start) % slot_size != 0) {
        return {};
      }
      return SmallOwner{slab, slot_address};
    }
  }

  return {};
}

void reset_small_classes() noexcept {
  for (SmallClassState& state : g_small_classes) {
    SmallSlabHeader* slab = state.slabs;
    while (slab != nullptr) {
      SmallSlabHeader* next = slab->next;
      os_release(slab, kSmallSlabSize);
      slab = next;
    }
    state = SmallClassState{};
  }
}

bool refill_small_class_locked(std::size_t class_index) noexcept {
  if (class_index >= memorable::kSmallSizeClassCount) {
    return false;
  }

  void* memory = os_reserve(kSmallSlabSize);
  if (memory == nullptr) {
    return false;
  }

  auto* slab = static_cast<SmallSlabHeader*>(memory);
  const std::size_t slot_size = small_slot_size(class_index);
  const std::uintptr_t slot_start = small_slab_slot_start(slab);
  const std::uintptr_t slab_end = reinterpret_cast<std::uintptr_t>(slab) + kSmallSlabSize;

  if (slot_start == 0 || slot_start >= slab_end || slot_size == 0) {
    os_release(memory, kSmallSlabSize);
    return false;
  }

  SmallClassState& state = g_small_classes[class_index];
  std::size_t slot_count = 0;
  for (std::size_t cursor = slot_start; cursor + slot_size <= slab_end; cursor += slot_size) {
    auto* slot = reinterpret_cast<FreeSlot*>(cursor);
    slot->next = state.free_list;
    state.free_list = slot;
    slot_count += 1;
  }

  if (slot_count == 0) {
    os_release(memory, kSmallSlabSize);
    return false;
  }

  slab->next = state.slabs;
  slab->class_index = class_index;
  slab->slot_count = slot_count;
  state.slabs = slab;
  state.free_count += slot_count;
  state.slab_count += 1;
  return true;
}

void* allocate_small_locked(std::size_t size) noexcept {
  const std::size_t class_index = memorable::my_small_size_class_index(size);
  if (class_index == memorable::kInvalidSizeClass) {
    return nullptr;
  }

  SmallClassState& state = g_small_classes[class_index];
  if (state.free_list == nullptr && !refill_small_class_locked(class_index)) {
    return nullptr;
  }

  FreeSlot* slot = state.free_list;
  state.free_list = slot->next;
  state.free_count -= 1;

  auto* header = reinterpret_cast<std::uint64_t*>(reinterpret_cast<std::byte*>(slot) + kSmallHeaderOffset);
  *header = static_cast<std::uint64_t>(class_index);
  g_arena.requested_bytes += size;
  g_arena.allocation_count += 1;
  return reinterpret_cast<std::byte*>(slot) + kSmallUserOffset;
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
  if (size <= kMaxSmallSizeClass) {
    return allocate_small_locked(size);
  }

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
  if (ptr == nullptr) {
    return;
  }

  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  const SmallOwner owner = find_small_owner(ptr);
  if (owner.slab == nullptr) {
    return;
  }

  auto* header = reinterpret_cast<std::uint64_t*>(static_cast<std::byte*>(ptr) - sizeof(std::uint64_t));
  const std::size_t class_index = static_cast<std::size_t>(*header);
  if (class_index != owner.slab->class_index || class_index >= memorable::kSmallSizeClassCount) {
    return;
  }

  SmallClassState& state = g_small_classes[class_index];
  auto* slot = reinterpret_cast<FreeSlot*>(owner.slot_address);
  slot->next = state.free_list;
  state.free_list = slot;
  state.free_count += 1;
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

bool my_allocator_refill_small_class_for_testing(std::size_t class_index) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return refill_small_class_locked(class_index);
}

std::size_t my_allocator_small_free_block_count_for_testing(std::size_t class_index) noexcept {
  if (class_index >= kSmallSizeClassCount) {
    return 0;
  }

  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return g_small_classes[class_index].free_count;
}

std::size_t my_allocator_small_slab_count_for_testing(std::size_t class_index) noexcept {
  if (class_index >= kSmallSizeClassCount) {
    return 0;
  }

  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return g_small_classes[class_index].slab_count;
}

AllocatorStats my_allocator_stats() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  std::size_t small_mapped_bytes = 0;
  for (const SmallClassState& state : g_small_classes) {
    small_mapped_bytes += state.slab_count * kSmallSlabSize;
  }

  return AllocatorStats{
      g_arena.size + small_mapped_bytes,
      g_arena.offset,
      g_arena.requested_bytes,
      g_arena.allocation_count,
  };
}

void my_allocator_reset_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  os_release(g_arena.base, g_arena.size);
  g_arena = BumpArena{};
  reset_small_classes();
}

}  // namespace memorable
