#pragma once

#include <cstddef>

namespace memorable::internal {

void* os_reserve(std::size_t size) noexcept;
void os_release(void* ptr, std::size_t size) noexcept;

}  // namespace memorable::internal
