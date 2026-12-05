#include "jpake/p256.hpp"

#include "jpake/error.hpp"

#include <random>

namespace jpake {

void default_random_bytes(std::uint8_t* output, std::size_t size) {
    if (output == nullptr || size == 0) {
        return;
    }
    static thread_local std::random_device random_device;
    for (std::size_t i = 0; i < size; ++i) {
        output[i] = static_cast<std::uint8_t>(random_device() & 0xffU);
    }
}

}  // namespace jpake
