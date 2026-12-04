#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

namespace teap {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

class ByteView {
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    ByteView() noexcept = default;

    ByteView(const Byte* data, std::size_t size) noexcept : data_(data), size_(size) {}

    ByteView(const Bytes& bytes) noexcept : data_(bytes.data()), size_(bytes.size()) {}

    ByteView(const std::string& text) noexcept
        : data_(reinterpret_cast<const Byte*>(text.data())), size_(text.size()) {}

    template <std::size_t N>
    ByteView(const std::array<Byte, N>& bytes) noexcept : data_(bytes.data()), size_(N) {}

    const Byte* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    Byte operator[](std::size_t index) const noexcept { return data_[index]; }

    Byte at(std::size_t index) const {
        if (index >= size_) {
            throw std::out_of_range("ByteView index out of range");
        }
        return data_[index];
    }

    ByteView subview(std::size_t offset, std::size_t count = npos) const noexcept {
        if (offset >= size_) {
            return ByteView{};
        }
        const std::size_t available = size_ - offset;
        const std::size_t selected = count == npos ? available : std::min(count, available);
        return ByteView(data_ + offset, selected);
    }

    bool equals(ByteView other) const noexcept {
        return size_ == other.size_ &&
               (size_ == 0 || std::memcmp(data_, other.data_, size_) == 0);
    }

private:
    const Byte* data_ = nullptr;
    std::size_t size_ = 0;
};

inline std::uint16_t load_be16(const Byte* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

inline std::uint32_t load_be32(const Byte* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void store_be16(Byte* p, std::uint16_t value) noexcept {
    p[0] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[1] = static_cast<Byte>(value & 0xFFu);
}

inline void store_be32(Byte* p, std::uint32_t value) noexcept {
    p[0] = static_cast<Byte>((value >> 24) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[2] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[3] = static_cast<Byte>(value & 0xFFu);
}

inline void store_be64(Byte* p, std::uint64_t value) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<Byte>((value >> (56 - 8 * i)) & 0xFFu);
    }
}

inline Bytes concatenate(std::initializer_list<ByteView> parts) {
    std::size_t total = 0;
    for (const ByteView& part : parts) {
        total += part.size();
    }
    Bytes result;
    result.reserve(total);
    for (const ByteView& part : parts) {
        result.insert(result.end(), part.data(), part.data() + part.size());
    }
    return result;
}

inline bool constant_time_equal(ByteView left, ByteView right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    Byte difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference = static_cast<Byte>(difference ^ (left[i] ^ right[i]));
    }
    return difference == 0;
}

std::string to_hex(ByteView bytes);

Bytes from_hex(const std::string& text);

} // namespace teap
