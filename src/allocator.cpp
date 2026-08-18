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
constexpr std::size_t kLargeAllocatedFlag = 1;
constexpr std::size_t kMinLargePayloadSize = 16;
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

struct SmallHeaderInfo {
  std::size_t class_index = memorable::kInvalidSizeClass;
  std::size_t requested_size = 0;
};

struct LargeBlockHeader {
  std::size_t size_and_flags;
  std::size_t requested_size;
  LargeBlockHeader* prev_free;
  LargeBlockHeader* next_free;
};

struct LargeBlockFooter {
  std::size_t size_and_flags;
};

static_assert(sizeof(LargeBlockHeader) % kAlignment == 0);

BumpArena g_arena;
std::array<SmallClassState, memorable::kSmallSizeClassCount> g_small_classes;
LargeBlockHeader* g_large_free_list = nullptr;
std::size_t g_large_block_count = 0;
std::size_t g_large_free_block_count = 0;
std::size_t g_active_requested_bytes = 0;
std::size_t g_active_payload_bytes = 0;
std::size_t g_peak_active_requested_bytes = 0;
std::size_t g_peak_active_payload_bytes = 0;
std::size_t g_active_allocation_count = 0;
std::mutex g_allocator_mutex;

void* os_reserve(std::size_t size) noexcept;
void os_release(void* ptr, std::size_t size) noexcept;
bool ensure_arena() noexcept;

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

std::uint64_t pack_small_header(std::size_t class_index, std::size_t requested_size) noexcept {
  return (static_cast<std::uint64_t>(requested_size) << 8) | static_cast<std::uint64_t>(class_index);
}

SmallHeaderInfo unpack_small_header(std::uint64_t header) noexcept {
  return SmallHeaderInfo{
      static_cast<std::size_t>(header & 0xFFu),
      static_cast<std::size_t>(header >> 8),
  };
}

std::size_t large_block_size(const LargeBlockHeader* header) noexcept {
  return header->size_and_flags & ~static_cast<std::size_t>(kAlignment - 1);
}

std::size_t large_payload_capacity(const LargeBlockHeader* header) noexcept {
  return large_block_size(header) - sizeof(LargeBlockHeader) - sizeof(LargeBlockFooter);
}

bool large_block_is_allocated(const LargeBlockHeader* header) noexcept {
  return (header->size_and_flags & kLargeAllocatedFlag) != 0;
}

void record_allocation(std::size_t requested_size, std::size_t payload_size) noexcept {
  g_arena.requested_bytes += requested_size;
  g_arena.allocation_count += 1;
  g_active_requested_bytes += requested_size;
  g_active_payload_bytes += payload_size;
  g_active_allocation_count += 1;
  g_peak_active_requested_bytes = std::max(g_peak_active_requested_bytes, g_active_requested_bytes);
  g_peak_active_payload_bytes = std::max(g_peak_active_payload_bytes, g_active_payload_bytes);
}

void record_free(std::size_t requested_size, std::size_t payload_size) noexcept {
  g_active_requested_bytes -= requested_size;
  g_active_payload_bytes -= payload_size;
  g_active_allocation_count -= 1;
}

std::size_t min_large_block_size() noexcept {
  return align_up(sizeof(LargeBlockHeader) + kMinLargePayloadSize + sizeof(LargeBlockFooter),
                  kAlignment);
}

LargeBlockHeader* large_header_from_payload(void* ptr) noexcept {
  if (ptr == nullptr || g_arena.base == nullptr) {
    return nullptr;
  }

  const std::uintptr_t user_address = reinterpret_cast<std::uintptr_t>(ptr);
  const std::uintptr_t arena_start = reinterpret_cast<std::uintptr_t>(g_arena.base);
  const std::uintptr_t arena_end = arena_start + g_arena.offset;
  if (user_address < arena_start + sizeof(LargeBlockHeader) || user_address >= arena_end) {
    return nullptr;
  }

  auto* header =
      reinterpret_cast<LargeBlockHeader*>(static_cast<std::byte*>(ptr) - sizeof(LargeBlockHeader));
  const std::uintptr_t header_address = reinterpret_cast<std::uintptr_t>(header);
  if (header_address < arena_start || header_address + sizeof(LargeBlockHeader) > arena_end) {
    return nullptr;
  }

  const std::size_t block_size = large_block_size(header);
  if (block_size < min_large_block_size() || block_size % kAlignment != 0 ||
      header_address + block_size > arena_end) {
    return nullptr;
  }
  return header;
}

void write_large_boundary_tags(LargeBlockHeader* header,
                               std::size_t block_size,
                               std::size_t requested_size,
                               bool allocated) noexcept {
  const std::size_t flags = allocated ? kLargeAllocatedFlag : 0;
  header->size_and_flags = block_size | flags;
  header->requested_size = requested_size;
  header->prev_free = nullptr;
  header->next_free = nullptr;

  auto* footer =
      reinterpret_cast<LargeBlockFooter*>(reinterpret_cast<std::byte*>(header) + block_size -
                                          sizeof(LargeBlockFooter));
  footer->size_and_flags = header->size_and_flags;
}

void insert_large_free_block_locked(LargeBlockHeader* block) noexcept {
  LargeBlockHeader* previous = nullptr;
  LargeBlockHeader* current = g_large_free_list;
  while (current != nullptr && current < block) {
    previous = current;
    current = current->next_free;
  }

  block->prev_free = previous;
  block->next_free = current;
  if (previous != nullptr) {
    previous->next_free = block;
  } else {
    g_large_free_list = block;
  }
  if (current != nullptr) {
    current->prev_free = block;
  }
  g_large_free_block_count += 1;
}

void remove_large_free_block_locked(LargeBlockHeader* block) noexcept {
  if (block->prev_free != nullptr) {
    block->prev_free->next_free = block->next_free;
  } else {
    g_large_free_list = block->next_free;
  }
  if (block->next_free != nullptr) {
    block->next_free->prev_free = block->prev_free;
  }

  block->prev_free = nullptr;
  block->next_free = nullptr;
  g_large_free_block_count -= 1;
}

LargeBlockHeader* find_large_free_block(std::size_t needed_block_size) noexcept {
  for (LargeBlockHeader* block = g_large_free_list; block != nullptr; block = block->next_free) {
    if (large_block_size(block) >= needed_block_size) {
      return block;
    }
  }
  return nullptr;
}

LargeBlockHeader* right_large_neighbor(LargeBlockHeader* block) noexcept {
  auto* neighbor = reinterpret_cast<LargeBlockHeader*>(reinterpret_cast<std::byte*>(block) +
                                                       large_block_size(block));
  if (g_arena.base == nullptr || reinterpret_cast<std::byte*>(neighbor) >= g_arena.base + g_arena.offset) {
    return nullptr;
  }
  if (large_block_size(neighbor) < min_large_block_size()) {
    return nullptr;
  }
  return neighbor;
}

LargeBlockHeader* left_large_neighbor(LargeBlockHeader* block) noexcept {
  if (g_arena.base == nullptr || reinterpret_cast<std::byte*>(block) == g_arena.base) {
    return nullptr;
  }

  auto* footer =
      reinterpret_cast<LargeBlockFooter*>(reinterpret_cast<std::byte*>(block) -
                                          sizeof(LargeBlockFooter));
  const std::size_t left_size = footer->size_and_flags & ~static_cast<std::size_t>(kAlignment - 1);
  if (left_size < min_large_block_size()) {
    return nullptr;
  }

  auto* neighbor =
      reinterpret_cast<LargeBlockHeader*>(reinterpret_cast<std::byte*>(block) - left_size);
  if (reinterpret_cast<std::byte*>(neighbor) < g_arena.base ||
      reinterpret_cast<std::byte*>(neighbor) + left_size != reinterpret_cast<std::byte*>(block)) {
    return nullptr;
  }
  return neighbor;
}

LargeBlockHeader* coalesce_large_block_locked(LargeBlockHeader* block) noexcept {
  std::size_t merged_size = large_block_size(block);
  LargeBlockHeader* merged = block;
  std::size_t merged_neighbor_count = 0;

  LargeBlockHeader* left = left_large_neighbor(block);
  if (left != nullptr && !large_block_is_allocated(left)) {
    remove_large_free_block_locked(left);
    merged = left;
    merged_size += large_block_size(left);
    merged_neighbor_count += 1;
  }

  LargeBlockHeader* right = right_large_neighbor(block);
  if (right != nullptr && !large_block_is_allocated(right)) {
    remove_large_free_block_locked(right);
    merged_size += large_block_size(right);
    merged_neighbor_count += 1;
  }

  write_large_boundary_tags(merged, merged_size, 0, false);
  g_large_block_count -= merged_neighbor_count;
  return merged;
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

  auto* header =
      reinterpret_cast<std::uint64_t*>(reinterpret_cast<std::byte*>(slot) + kSmallHeaderOffset);
  *header = pack_small_header(class_index, size);
  record_allocation(size, memorable::kSmallSizeClasses[class_index]);
  return reinterpret_cast<std::byte*>(slot) + kSmallUserOffset;
}

void* allocate_large_locked(std::size_t size) noexcept {
  if (!ensure_arena()) {
    return nullptr;
  }

  const std::size_t aligned_offset = align_up(g_arena.offset, kAlignment);
  const std::size_t payload_size = align_up(size, kAlignment);
  if (aligned_offset == 0 && g_arena.offset != 0) {
    return nullptr;
  }
  if (payload_size == 0) {
    return nullptr;
  }
  if (payload_size > std::numeric_limits<std::size_t>::max() - sizeof(LargeBlockHeader) -
                         sizeof(LargeBlockFooter)) {
    return nullptr;
  }

  const std::size_t needed_block_size =
      align_up(sizeof(LargeBlockHeader) + payload_size + sizeof(LargeBlockFooter), kAlignment);
  if (needed_block_size == 0) {
    return nullptr;
  }

  LargeBlockHeader* reusable = find_large_free_block(needed_block_size);
  if (reusable != nullptr) {
    remove_large_free_block_locked(reusable);

    const std::size_t reusable_size = large_block_size(reusable);
    const std::size_t leftover_size = reusable_size - needed_block_size;
    if (leftover_size >= min_large_block_size()) {
      auto* remainder =
          reinterpret_cast<LargeBlockHeader*>(reinterpret_cast<std::byte*>(reusable) +
                                              needed_block_size);
      write_large_boundary_tags(remainder, leftover_size, 0, false);
      insert_large_free_block_locked(remainder);
      write_large_boundary_tags(reusable, needed_block_size, size, true);
      g_large_block_count += 1;
    } else {
      write_large_boundary_tags(reusable, reusable_size, size, true);
    }

    record_allocation(size, large_payload_capacity(reusable));
    return reinterpret_cast<std::byte*>(reusable) + sizeof(LargeBlockHeader);
  }

  if (aligned_offset > g_arena.size || needed_block_size > g_arena.size - aligned_offset) {
    return nullptr;
  }

  auto* header = reinterpret_cast<LargeBlockHeader*>(g_arena.base + aligned_offset);
  write_large_boundary_tags(header, needed_block_size, size, true);

  g_arena.offset = aligned_offset + needed_block_size;
  record_allocation(size, large_payload_capacity(header));
  g_large_block_count += 1;
  return reinterpret_cast<std::byte*>(header) + sizeof(LargeBlockHeader);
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

  return allocate_large_locked(size);
}

extern "C" void my_free(void* ptr) noexcept {
  if (ptr == nullptr) {
    return;
  }

  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  const SmallOwner owner = find_small_owner(ptr);
  if (owner.slab == nullptr) {
    LargeBlockHeader* header = large_header_from_payload(ptr);
    if (header != nullptr && large_block_is_allocated(header)) {
      const std::size_t requested_size = header->requested_size;
      const std::size_t payload_size = large_payload_capacity(header);
      write_large_boundary_tags(header, large_block_size(header), header->requested_size, false);
      record_free(requested_size, payload_size);
      insert_large_free_block_locked(coalesce_large_block_locked(header));
    }
    return;
  }

  auto* header = reinterpret_cast<std::uint64_t*>(static_cast<std::byte*>(ptr) - sizeof(std::uint64_t));
  const SmallHeaderInfo header_info = unpack_small_header(*header);
  const std::size_t class_index = header_info.class_index;
  if (class_index != owner.slab->class_index || class_index >= memorable::kSmallSizeClassCount) {
    return;
  }

  SmallClassState& state = g_small_classes[class_index];
  auto* slot = reinterpret_cast<FreeSlot*>(owner.slot_address);
  slot->next = state.free_list;
  state.free_list = slot;
  state.free_count += 1;
  record_free(header_info.requested_size, memorable::kSmallSizeClasses[class_index]);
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

std::size_t my_allocator_large_block_count_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return g_large_block_count;
}

std::size_t my_allocator_large_free_block_count_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  return g_large_free_block_count;
}

bool my_allocator_large_free_list_is_address_ordered_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  const LargeBlockHeader* previous = nullptr;
  for (const LargeBlockHeader* current = g_large_free_list; current != nullptr;
       current = current->next_free) {
    if (previous != nullptr && previous >= current) {
      return false;
    }
    previous = current;
  }
  return true;
}

std::size_t my_allocator_large_block_size_for_testing(void* ptr) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  LargeBlockHeader* header = large_header_from_payload(ptr);
  if (header == nullptr) {
    return 0;
  }
  return large_block_size(header);
}

std::size_t my_allocator_large_payload_capacity_for_testing(void* ptr) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  LargeBlockHeader* header = large_header_from_payload(ptr);
  if (header == nullptr) {
    return 0;
  }
  return large_payload_capacity(header);
}

bool my_allocator_large_block_is_free_for_testing(void* ptr) noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  LargeBlockHeader* header = large_header_from_payload(ptr);
  if (header == nullptr) {
    return false;
  }
  return !large_block_is_allocated(header);
}

AllocatorStats my_allocator_stats() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  std::size_t small_mapped_bytes = 0;
  std::size_t free_payload_bytes = 0;
  std::size_t largest_free_payload_bytes = 0;
  for (const SmallClassState& state : g_small_classes) {
    small_mapped_bytes += state.slab_count * kSmallSlabSize;
  }
  for (std::size_t i = 0; i < kSmallSizeClassCount; ++i) {
    const std::size_t free_bytes = g_small_classes[i].free_count * kSmallSizeClasses[i];
    free_payload_bytes += free_bytes;
    if (g_small_classes[i].free_count > 0) {
      largest_free_payload_bytes = std::max(largest_free_payload_bytes, kSmallSizeClasses[i]);
    }
  }
  for (const LargeBlockHeader* block = g_large_free_list; block != nullptr;
       block = block->next_free) {
    const std::size_t payload_capacity = large_payload_capacity(block);
    free_payload_bytes += payload_capacity;
    largest_free_payload_bytes = std::max(largest_free_payload_bytes, payload_capacity);
  }

  return AllocatorStats{
      g_arena.size + small_mapped_bytes,
      g_arena.offset,
      g_arena.requested_bytes,
      g_arena.allocation_count,
      g_active_requested_bytes,
      g_active_payload_bytes,
      g_peak_active_requested_bytes,
      g_peak_active_payload_bytes,
      g_active_allocation_count,
      free_payload_bytes,
      largest_free_payload_bytes,
  };
}

void my_allocator_reset_for_testing() noexcept {
  std::lock_guard<std::mutex> lock(g_allocator_mutex);
  os_release(g_arena.base, g_arena.size);
  g_arena = BumpArena{};
  g_large_free_list = nullptr;
  g_large_block_count = 0;
  g_large_free_block_count = 0;
  g_active_requested_bytes = 0;
  g_active_payload_bytes = 0;
  g_peak_active_requested_bytes = 0;
  g_peak_active_payload_bytes = 0;
  g_active_allocation_count = 0;
  reset_small_classes();
}

}  // namespace memorable
