#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wg {

inline constexpr std::size_t kKeySize = 32;
inline constexpr std::size_t kHashSize = 32;
inline constexpr std::size_t kTagSize = 16;
inline constexpr std::size_t kMacSize = 16;
inline constexpr std::size_t kTai64nSize = 12;

using Key = std::array<std::uint8_t, kKeySize>;
using Hash = std::array<std::uint8_t, kHashSize>;
using Mac = std::array<std::uint8_t, kMacSize>;
using Tai64n = std::array<std::uint8_t, kTai64nSize>;

struct ByteSpan {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    constexpr ByteSpan() noexcept = default;
    constexpr ByteSpan(const std::uint8_t* bytes, std::size_t length) noexcept
        : data(bytes), size(length) {}
    ByteSpan(const std::vector<std::uint8_t>& bytes) noexcept
        : data(bytes.data()), size(bytes.size()) {}
    template <std::size_t N>
    constexpr ByteSpan(const std::array<std::uint8_t, N>& bytes) noexcept
        : data(bytes.data()), size(N) {}
};

inline void secure_zero(void* memory, std::size_t size) noexcept {
    auto* bytes = static_cast<volatile std::uint8_t*>(memory);
    while (size-- > 0) {
        *bytes++ = 0;
    }
}

inline bool constant_time_equal(const std::uint8_t* left,
                                const std::uint8_t* right,
                                std::size_t size) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

inline bool key_is_zero(const Key& key) noexcept {
    Key zero{};
    return constant_time_equal(key.data(), zero.data(), key.size());
}

inline std::uint32_t read_u32_le(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8U) |
           (static_cast<std::uint32_t>(bytes[2]) << 16U) |
           (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

inline std::uint64_t read_u64_le(const std::uint8_t* bytes) noexcept {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(bytes[i]) << (8U * i);
    }
    return value;
}

inline void write_u32_le(std::uint8_t* bytes, std::uint32_t value) noexcept {
    for (unsigned i = 0; i < 4; ++i) {
        bytes[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU);
    }
}

inline void write_u64_le(std::uint8_t* bytes, std::uint64_t value) noexcept {
    for (unsigned i = 0; i < 8; ++i) {
        bytes[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU);
    }
}

}  // namespace wg
