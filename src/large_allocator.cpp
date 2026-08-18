#include "internal/large_allocator.h"

#include "internal/platform_memory.h"

namespace memorable::internal {
namespace {

struct BumpArena {
  std::byte* base = nullptr;
  std::size_t size = 0;
  std::size_t offset = 0;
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
LargeBlockHeader* g_large_free_list = nullptr;
std::size_t g_large_block_count = 0;
std::size_t g_large_free_block_count = 0;

std::size_t large_block_size(const LargeBlockHeader* header) noexcept {
  return header->size_and_flags & ~static_cast<std::size_t>(kAlignment - 1);
}

std::size_t large_payload_capacity(const LargeBlockHeader* header) noexcept {
  return large_block_size(header) - sizeof(LargeBlockHeader) - sizeof(LargeBlockFooter);
}

bool large_block_is_allocated(const LargeBlockHeader* header) noexcept {
  return (header->size_and_flags & kLargeAllocatedFlag) != 0;
}

std::size_t min_large_block_size() noexcept {
  return align_up(sizeof(LargeBlockHeader) + kMinLargePayloadSize + sizeof(LargeBlockFooter),
                  kAlignment);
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
  return true;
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

void insert_large_free_block(LargeBlockHeader* block) noexcept {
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

void remove_large_free_block(LargeBlockHeader* block) noexcept {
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
  if (g_arena.base == nullptr ||
      reinterpret_cast<std::byte*>(neighbor) >= g_arena.base + g_arena.offset) {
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

LargeBlockHeader* coalesce_large_block(LargeBlockHeader* block) noexcept {
  std::size_t merged_size = large_block_size(block);
  LargeBlockHeader* merged = block;
  std::size_t merged_neighbor_count = 0;

  LargeBlockHeader* left = left_large_neighbor(block);
  if (left != nullptr && !large_block_is_allocated(left)) {
    remove_large_free_block(left);
    merged = left;
    merged_size += large_block_size(left);
    merged_neighbor_count += 1;
  }

  LargeBlockHeader* right = right_large_neighbor(block);
  if (right != nullptr && !large_block_is_allocated(right)) {
    remove_large_free_block(right);
    merged_size += large_block_size(right);
    merged_neighbor_count += 1;
  }

  write_large_boundary_tags(merged, merged_size, 0, false);
  g_large_block_count -= merged_neighbor_count;
  return merged;
}

}  // namespace

AllocationResult allocate_large(std::size_t size) noexcept {
  if (!ensure_arena()) {
    return {};
  }

  const std::size_t aligned_offset = align_up(g_arena.offset, kAlignment);
  const std::size_t payload_size = align_up(size, kAlignment);
  if (aligned_offset == 0 && g_arena.offset != 0) {
    return {};
  }
  if (payload_size == 0) {
    return {};
  }
  if (payload_size > std::numeric_limits<std::size_t>::max() - sizeof(LargeBlockHeader) -
                         sizeof(LargeBlockFooter)) {
    return {};
  }

  const std::size_t needed_block_size =
      align_up(sizeof(LargeBlockHeader) + payload_size + sizeof(LargeBlockFooter), kAlignment);
  if (needed_block_size == 0) {
    return {};
  }

  LargeBlockHeader* reusable = find_large_free_block(needed_block_size);
  if (reusable != nullptr) {
    remove_large_free_block(reusable);

    const std::size_t reusable_size = large_block_size(reusable);
    const std::size_t leftover_size = reusable_size - needed_block_size;
    if (leftover_size >= min_large_block_size()) {
      auto* remainder =
          reinterpret_cast<LargeBlockHeader*>(reinterpret_cast<std::byte*>(reusable) +
                                              needed_block_size);
      write_large_boundary_tags(remainder, leftover_size, 0, false);
      insert_large_free_block(remainder);
      write_large_boundary_tags(reusable, needed_block_size, size, true);
      g_large_block_count += 1;
    } else {
      write_large_boundary_tags(reusable, reusable_size, size, true);
    }

    return AllocationResult{
        reinterpret_cast<std::byte*>(reusable) + sizeof(LargeBlockHeader),
        size,
        large_payload_capacity(reusable),
    };
  }

  if (aligned_offset > g_arena.size || needed_block_size > g_arena.size - aligned_offset) {
    return {};
  }

  auto* header = reinterpret_cast<LargeBlockHeader*>(g_arena.base + aligned_offset);
  write_large_boundary_tags(header, needed_block_size, size, true);

  g_arena.offset = aligned_offset + needed_block_size;
  g_large_block_count += 1;
  return AllocationResult{
      reinterpret_cast<std::byte*>(header) + sizeof(LargeBlockHeader),
      size,
      large_payload_capacity(header),
  };
}

FreeResult free_large(void* ptr) noexcept {
  LargeBlockHeader* header = large_header_from_payload(ptr);
  if (header == nullptr || !large_block_is_allocated(header)) {
    return {};
  }

  const std::size_t requested_size = header->requested_size;
  const std::size_t payload_size = large_payload_capacity(header);
  write_large_boundary_tags(header, large_block_size(header), header->requested_size, false);
  insert_large_free_block(coalesce_large_block(header));
  return FreeResult{true, requested_size, payload_size};
}

void reset_large_allocator() noexcept {
  os_release(g_arena.base, g_arena.size);
  g_arena = BumpArena{};
  g_large_free_list = nullptr;
  g_large_block_count = 0;
  g_large_free_block_count = 0;
}

std::size_t large_mapped_bytes() noexcept {
  return g_arena.size;
}

std::size_t large_bump_offset() noexcept {
  return g_arena.offset;
}

std::size_t large_block_count() noexcept {
  return g_large_block_count;
}

std::size_t large_free_block_count() noexcept {
  return g_large_free_block_count;
}

bool large_free_list_is_address_ordered() noexcept {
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

std::size_t large_block_size_from_payload(void* ptr) noexcept {
  LargeBlockHeader* header = large_header_from_payload(ptr);
  if (header == nullptr) {
    return 0;
  }
  return large_block_size(header);
}

std::size_t large_payload_capacity_from_payload(void* ptr) noexcept {
  LargeBlockHeader* header = large_header_from_payload(ptr);
  if (header == nullptr) {
    return 0;
  }
  return large_payload_capacity(header);
}

bool large_block_is_free_from_payload(void* ptr) noexcept {
  LargeBlockHeader* header = large_header_from_payload(ptr);
  if (header == nullptr) {
    return false;
  }
  return !large_block_is_allocated(header);
}

std::size_t large_free_payload_bytes() noexcept {
  std::size_t free_bytes = 0;
  for (const LargeBlockHeader* block = g_large_free_list; block != nullptr;
       block = block->next_free) {
    free_bytes += large_payload_capacity(block);
  }
  return free_bytes;
}

std::size_t large_largest_free_payload_bytes() noexcept {
  std::size_t largest_free = 0;
  for (const LargeBlockHeader* block = g_large_free_list; block != nullptr;
       block = block->next_free) {
    largest_free = std::max(largest_free, large_payload_capacity(block));
  }
  return largest_free;
}

}  // namespace memorable::internal
