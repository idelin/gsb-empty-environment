#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace jpake {

using RandomBytes = std::function<void(std::uint8_t* output, std::size_t size)>;

void default_random_bytes(std::uint8_t* output, std::size_t size);

}  // namespace jpake
