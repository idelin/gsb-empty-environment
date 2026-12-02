#include "u2f/bytes.hpp"

#include <cstdint>

namespace u2f {

bool constant_time_equal(const uint8_t* left, std::size_t left_size,
                         const uint8_t* right, std::size_t right_size) noexcept {
    if (left_size != right_size) {
        return false;
    }
    if (left_size == 0) {
        return true;
    }

    // Volatile accumulation prevents the compiler from shortening the compare
    // on the first mismatch. The accumulator is nonzero iff any byte differs.
    volatile uint8_t difference = 0;
    for (std::size_t i = 0; i < left_size; ++i) {
        difference = static_cast<uint8_t>(
            difference | static_cast<uint8_t>(left[i] ^ right[i]));
    }
    return difference == 0;
}

bool constant_time_equal(Bytes left, Bytes right) noexcept {
    return constant_time_equal(left.data(), left.size(), right.data(), right.size());
}

bool constant_time_equal(std::string_view left, std::string_view right) noexcept {
    return constant_time_equal(reinterpret_cast<const uint8_t*>(left.data()), left.size(),
                               reinterpret_cast<const uint8_t*>(right.data()), right.size());
}

} // namespace u2f
