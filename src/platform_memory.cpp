#include "internal/platform_memory.h"

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace memorable::internal {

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

}  // namespace memorable::internal
