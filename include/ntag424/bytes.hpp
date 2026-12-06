#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ntag424 {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

inline std::string hexEncode(const Byte* data, std::size_t size) {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string result;
    result.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result[i * 2] = kDigits[data[i] >> 4];
        result[i * 2 + 1] = kDigits[data[i] & 0x0F];
    }
    return result;
}

inline std::string hexEncode(const Bytes& data) {
    return hexEncode(data.data(), data.size());
}

template <std::size_t N>
inline std::string hexEncode(const std::array<Byte, N>& data) {
    return hexEncode(data.data(), data.size());
}

inline int hexNibble(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

inline Bytes hexDecode(std::string_view text) {
    if (text.size() % 2 != 0) {
        throw std::invalid_argument("hex input has odd length");
    }
    Bytes result;
    result.resize(text.size() / 2);
    for (std::size_t i = 0; i < result.size(); ++i) {
        const int high = hexNibble(text[i * 2]);
        const int low = hexNibble(text[i * 2 + 1]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("hex input contains a non-hex character");
        }
        result[i] = static_cast<Byte>((high << 4) | low);
    }
    return result;
}

inline bool constantTimeEqual(const Byte* left, std::size_t leftSize,
                              const Byte* right, std::size_t rightSize) noexcept {
    if (leftSize != rightSize) {
        return false;
    }

    Byte difference = 0;
    for (std::size_t i = 0; i < leftSize; ++i) {
        difference = static_cast<Byte>(difference ^ left[i] ^ right[i]);
    }
    return difference == 0;
}

inline bool constantTimeEqual(const Bytes& left, const Bytes& right) noexcept {
    return constantTimeEqual(left.data(), left.size(), right.data(), right.size());
}

template <std::size_t N>
inline bool constantTimeEqual(const std::array<Byte, N>& left,
                              const std::array<Byte, N>& right) noexcept {
    Byte difference = 0;
    for (std::size_t i = 0; i < N; ++i) {
        difference = static_cast<Byte>(difference ^ left[i] ^ right[i]);
    }
    return difference == 0;
}

inline void secureZero(Bytes& value) noexcept {
    std::fill(value.begin(), value.end(), Byte{0});
    std::atomic_signal_fence(std::memory_order_seq_cst);
}

inline Bytes concatenate(std::initializer_list<Bytes> parts) {
    std::size_t total = 0;
    for (const Bytes& part : parts) {
        total += part.size();
    }
    Bytes result;
    result.reserve(total);
    for (const Bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

} // namespace ntag424
