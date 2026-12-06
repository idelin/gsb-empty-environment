#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <array>
#include <vector>

namespace s2 {

using Byte = std::uint8_t;
using ByteVector = std::vector<Byte>;

class ByteSpan {
public:
    ByteSpan() = default;

    ByteSpan(const Byte* data, std::size_t size) : data_(data), size_(size) {}

    template <std::size_t N>
    ByteSpan(const std::array<Byte, N>& value) : data_(value.data()), size_(N) {}

    ByteSpan(const ByteVector& value) : data_(value.data()), size_(value.size()) {}

    const Byte* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    Byte operator[](std::size_t index) const { return data_[index]; }

    ByteSpan subspan(std::size_t offset, std::size_t count) const {
        return ByteSpan(data_ + offset, count);
    }

private:
    const Byte* data_ = nullptr;
    std::size_t size_ = 0;
};

inline std::uint16_t loadBe16(const Byte* pointer) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(pointer[0]) << 8) |
                                      static_cast<std::uint16_t>(pointer[1]));
}

inline std::uint32_t loadBe32(const Byte* pointer) {
    return (static_cast<std::uint32_t>(pointer[0]) << 24) |
           (static_cast<std::uint32_t>(pointer[1]) << 16) |
           (static_cast<std::uint32_t>(pointer[2]) << 8) |
           static_cast<std::uint32_t>(pointer[3]);
}

inline void storeBe16(Byte* pointer, std::uint16_t value) {
    pointer[0] = static_cast<Byte>(value >> 8);
    pointer[1] = static_cast<Byte>(value);
}

inline void storeBe32(Byte* pointer, std::uint32_t value) {
    pointer[0] = static_cast<Byte>(value >> 24);
    pointer[1] = static_cast<Byte>(value >> 16);
    pointer[2] = static_cast<Byte>(value >> 8);
    pointer[3] = static_cast<Byte>(value);
}

inline void appendBytes(ByteVector& output, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const Byte*>(data);
    output.insert(output.end(), bytes, bytes + size);
}

inline void appendU8(ByteVector& output, Byte value) {
    output.push_back(value);
}

inline void appendBe16(ByteVector& output, std::uint16_t value) {
    Byte buffer[2];
    storeBe16(buffer, value);
    appendBytes(output, buffer, sizeof(buffer));
}

inline void appendBe32(ByteVector& output, std::uint32_t value) {
    Byte buffer[4];
    storeBe32(buffer, value);
    appendBytes(output, buffer, sizeof(buffer));
}

inline ByteVector concatenate(ByteSpan left, ByteSpan right) {
    ByteVector result;
    result.reserve(left.size() + right.size());
    result.insert(result.end(), left.data(), left.data() + left.size());
    result.insert(result.end(), right.data(), right.data() + right.size());
    return result;
}

inline bool constantTimeEquals(ByteSpan left, ByteSpan right) {
    if (left.size() != right.size()) {
        return false;
    }
    Byte difference = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        difference = static_cast<Byte>(difference ^ (left[index] ^ right[index]));
    }
    return difference == 0;
}

inline void secureWipe(ByteVector& value) {
    volatile Byte* pointer = value.data();
    for (std::size_t index = 0; index < value.size(); ++index) {
        pointer[index] = 0;
    }
}

}  // namespace s2
