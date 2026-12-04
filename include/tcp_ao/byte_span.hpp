#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tcp_ao {

class ByteView {
public:
    ByteView() = default;
    ByteView(const uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    ByteView(const std::vector<uint8_t>& bytes) : data_(bytes.data()), size_(bytes.size()) {}
    template <std::size_t N>
    ByteView(const std::array<uint8_t, N>& bytes) : data_(bytes.data()), size_(N) {}

    const uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    uint8_t operator[](std::size_t index) const noexcept { return data_[index]; }
    const uint8_t* begin() const noexcept { return data_; }
    const uint8_t* end() const noexcept { return data_ + size_; }

    ByteView subspan(std::size_t offset, std::size_t count = static_cast<std::size_t>(-1)) const {
        if (offset >= size_) {
            return {};
        }
        const std::size_t available = size_ - offset;
        return ByteView(data_ + offset, count > available ? available : count);
    }

    std::vector<uint8_t> to_vector() const {
        return std::vector<uint8_t>(data_, data_ + size_);
    }

private:
    const uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

using ByteSpan = ByteView;

inline uint16_t read_be16(const uint8_t* bytes) {
    return static_cast<uint16_t>((static_cast<uint16_t>(bytes[0]) << 8) | bytes[1]);
}

inline uint32_t read_be32(const uint8_t* bytes) {
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) |
           static_cast<uint32_t>(bytes[3]);
}

inline void write_be16(uint8_t* bytes, uint16_t value) {
    bytes[0] = static_cast<uint8_t>(value >> 8);
    bytes[1] = static_cast<uint8_t>(value);
}

inline void write_be32(uint8_t* bytes, uint32_t value) {
    bytes[0] = static_cast<uint8_t>(value >> 24);
    bytes[1] = static_cast<uint8_t>(value >> 16);
    bytes[2] = static_cast<uint8_t>(value >> 8);
    bytes[3] = static_cast<uint8_t>(value);
}

inline bool constant_time_equal(ByteView left, ByteView right) {
    if (left.size() != right.size()) {
        return false;
    }
    uint8_t difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference |= static_cast<uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

inline std::string to_hex(ByteView bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[i * 2] = digits[bytes[i] >> 4];
        result[i * 2 + 1] = digits[bytes[i] & 0x0F];
    }
    return result;
}

} // namespace tcp_ao
