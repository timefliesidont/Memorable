#include "memorable/allocator.h"

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <unistd.h>

namespace {

std::atomic_bool g_logged_malloc{false};
bool g_log_enabled = false;

void write_message(const char* message) noexcept {
  std::size_t length = 0;
  while (message[length] != '\0') {
    ++length;
  }
  (void)::write(STDERR_FILENO, message, length);
}

void log_first_malloc() noexcept {
  if (!g_log_enabled) {
    return;
  }

  bool expected = false;
  if (g_logged_malloc.compare_exchange_strong(expected, true)) {
    write_message("[memorable] malloc/free interposition active\n");
  }
}

__attribute__((constructor)) void initialize_interpose_logging() noexcept {
  g_log_enabled = std::getenv("MEMORABLE_INTERPOSE_LOG") != nullptr;
}

extern "C" void* memorable_interposed_malloc(std::size_t size) noexcept {
  log_first_malloc();
  return my_malloc(size);
}

extern "C" void memorable_interposed_free(void* ptr) noexcept {
  my_free(ptr);
}

}  // namespace

#if defined(__APPLE__)

extern "C" void* malloc(std::size_t size);
extern "C" void free(void* ptr);

namespace {

struct InterposeEntry {
  const void* replacement;
  const void* replaced;
};

__attribute__((used)) static const InterposeEntry kInterposeEntries[]
    __attribute__((section("__DATA,__interpose"))) = {
        {reinterpret_cast<const void*>(memorable_interposed_malloc),
         reinterpret_cast<const void*>(malloc)},
        {reinterpret_cast<const void*>(memorable_interposed_free),
         reinterpret_cast<const void*>(free)},
};

}  // namespace

#elif defined(__linux__)

extern "C" void* malloc(std::size_t size) noexcept {
  return memorable_interposed_malloc(size);
}

extern "C" void free(void* ptr) noexcept {
  memorable_interposed_free(ptr);
}

#endif
