#include <cstdlib>
#include <unistd.h>

namespace {

volatile unsigned char g_sink = 0;

}  // namespace

int main() {
  constexpr std::size_t kSize = 128;
  void* memory = std::malloc(kSize);
  if (memory == nullptr) {
    return 1;
  }

  auto* bytes = static_cast<unsigned char*>(memory);
  for (std::size_t i = 0; i < kSize; ++i) {
    bytes[i] = static_cast<unsigned char>(i);
    g_sink ^= bytes[i];
  }

  std::free(memory);

  constexpr char kMessage[] = "interpose demo completed\n";
  (void)::write(STDOUT_FILENO, kMessage, sizeof(kMessage) - 1);
  return 0;
}
