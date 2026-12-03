#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace matter_case {

using Bytes = std::vector<uint8_t>;

struct ByteView {
    const uint8_t* data = nullptr;
    size_t size = 0;

    ByteView() = default;
    ByteView(const uint8_t* data_value, size_t size_value)
        : data(data_value), size(size_value) {}
    ByteView(const Bytes& bytes) : data(bytes.data()), size(bytes.size()) {}
    ByteView(const std::string& text)
        : data(reinterpret_cast<const uint8_t*>(text.data())), size(text.size()) {}
    ByteView(const char* text)
        : data(reinterpret_cast<const uint8_t*>(text)), size(std::strlen(text)) {}
    ByteView(std::string_view text)
        : data(reinterpret_cast<const uint8_t*>(text.data())), size(text.size()) {}

    const uint8_t& operator[](size_t index) const { return data[index]; }
};

inline Bytes bytesFrom(const uint8_t* data, size_t size) {
    return Bytes(data, data + size);
}

inline Bytes bytesFromString(std::string_view text) {
    return Bytes(reinterpret_cast<const uint8_t*>(text.data()),
                 reinterpret_cast<const uint8_t*>(text.data()) + text.size());
}

inline std::string stringFromBytes(const Bytes& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

inline uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t readLe64(const uint8_t* p) {
    return static_cast<uint64_t>(readLe32(p)) |
           (static_cast<uint64_t>(readLe32(p + 4)) << 32);
}

inline void writeLe16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value & 0xff);
    p[1] = static_cast<uint8_t>((value >> 8) & 0xff);
}

inline void writeLe32(uint8_t* p, uint32_t value) {
    for (size_t i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xff);
}

inline void writeLe64(uint8_t* p, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((value >> (8 * i)) & 0xff);
}

inline Bytes le64Bytes(uint64_t value) {
    Bytes out(8);
    writeLe64(out.data(), value);
    return out;
}

inline bool constantTimeEqual(const Bytes& left, const Bytes& right) {
    if (left.size() != right.size()) return false;
    uint8_t difference = 0;
    for (size_t i = 0; i < left.size(); ++i) difference |= static_cast<uint8_t>(left[i] ^ right[i]);
    return difference == 0;
}

inline bool constantTimeEqual(ByteView left, ByteView right) {
    if (left.size != right.size) return false;
    uint8_t difference = 0;
    for (size_t i = 0; i < left.size; ++i)
        difference |= static_cast<uint8_t>(left.data[i] ^ right.data[i]);
    return difference == 0;
}

inline Bytes concatBytes(std::initializer_list<ByteView> parts) {
    size_t total = 0;
    for (const ByteView& part : parts) total += part.size;
    Bytes out;
    out.reserve(total);
    for (const ByteView& part : parts)
        out.insert(out.end(), part.data, part.data + part.size);
    return out;
}

inline void secureZero(Bytes& bytes) {
    std::fill(bytes.begin(), bytes.end(), static_cast<uint8_t>(0));
}

}  // namespace matter_case
