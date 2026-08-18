#include "internal/small_allocator.h"

#include "internal/platform_memory.h"

#include <array>
#include <cstdint>

namespace memorable::internal {
namespace {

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

std::array<SmallClassState, memorable::kSmallSizeClassCount> g_small_classes;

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

std::uintptr_t small_slab_slot_start(SmallSlabHeader* slab) noexcept {
  const std::uintptr_t raw_slot_start =
      reinterpret_cast<std::uintptr_t>(slab) + sizeof(SmallSlabHeader);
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

}  // namespace

bool refill_small_class(std::size_t class_index) noexcept {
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

AllocationResult allocate_small(std::size_t size) noexcept {
  const std::size_t class_index = small_size_class_index(size);
  if (class_index == memorable::kInvalidSizeClass) {
    return {};
  }

  SmallClassState& state = g_small_classes[class_index];
  if (state.free_list == nullptr && !refill_small_class(class_index)) {
    return {};
  }

  FreeSlot* slot = state.free_list;
  state.free_list = slot->next;
  state.free_count -= 1;

  auto* header =
      reinterpret_cast<std::uint64_t*>(reinterpret_cast<std::byte*>(slot) + kSmallHeaderOffset);
  *header = pack_small_header(class_index, size);
  return AllocationResult{
      reinterpret_cast<std::byte*>(slot) + kSmallUserOffset,
      size,
      memorable::kSmallSizeClasses[class_index],
  };
}

FreeResult free_small(void* ptr) noexcept {
  const SmallOwner owner = find_small_owner(ptr);
  if (owner.slab == nullptr) {
    return {};
  }

  auto* header =
      reinterpret_cast<std::uint64_t*>(static_cast<std::byte*>(ptr) - sizeof(std::uint64_t));
  const SmallHeaderInfo header_info = unpack_small_header(*header);
  const std::size_t class_index = header_info.class_index;
  if (class_index != owner.slab->class_index || class_index >= memorable::kSmallSizeClassCount) {
    return {};
  }

  SmallClassState& state = g_small_classes[class_index];
  auto* slot = reinterpret_cast<FreeSlot*>(owner.slot_address);
  slot->next = state.free_list;
  state.free_list = slot;
  state.free_count += 1;

  return FreeResult{
      true,
      header_info.requested_size,
      memorable::kSmallSizeClasses[class_index],
  };
}

void reset_small_allocator() noexcept {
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

std::size_t small_free_block_count(std::size_t class_index) noexcept {
  if (class_index >= memorable::kSmallSizeClassCount) {
    return 0;
  }
  return g_small_classes[class_index].free_count;
}

std::size_t small_slab_count(std::size_t class_index) noexcept {
  if (class_index >= memorable::kSmallSizeClassCount) {
    return 0;
  }
  return g_small_classes[class_index].slab_count;
}

std::size_t small_mapped_bytes() noexcept {
  std::size_t mapped_bytes = 0;
  for (const SmallClassState& state : g_small_classes) {
    mapped_bytes += state.slab_count * kSmallSlabSize;
  }
  return mapped_bytes;
}

std::size_t small_free_payload_bytes() noexcept {
  std::size_t free_bytes = 0;
  for (std::size_t i = 0; i < memorable::kSmallSizeClassCount; ++i) {
    free_bytes += g_small_classes[i].free_count * memorable::kSmallSizeClasses[i];
  }
  return free_bytes;
}

std::size_t small_largest_free_payload_bytes() noexcept {
  std::size_t largest_free = 0;
  for (std::size_t i = 0; i < memorable::kSmallSizeClassCount; ++i) {
    if (g_small_classes[i].free_count > 0) {
      largest_free = std::max(largest_free, memorable::kSmallSizeClasses[i]);
    }
  }
  return largest_free;
}

}  // namespace memorable::internal
