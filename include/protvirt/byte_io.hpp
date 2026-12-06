#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <array>
#include <string>
#include <vector>

namespace protvirt {

// Minimal non-owning contiguous span (C++17 has no std::span).
template <typename T>
class Span {
public:
    Span() : data_(nullptr), size_(0) {}
    Span(T* data, std::size_t size) : data_(data), size_(size) {}
    template <std::size_t N>
    explicit Span(T (&arr)[N]) : data_(arr), size_(N) {}
    template <class U, class Alloc>
    Span(std::vector<U, Alloc>& v) : data_(v.data()), size_(v.size()) {}
    template <class U, class Alloc>
    Span(const std::vector<U, Alloc>& v) : data_(v.data()), size_(v.size()) {}
    template <class U, std::size_t N>
    Span(std::array<U, N>& a) : data_(a.data()), size_(N) {}
    template <class U, std::size_t N>
    Span(const std::array<U, N>& a) : data_(a.data()), size_(N) {}

    T* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    T& operator[](std::size_t i) const { return data_[i]; }
    T* begin() const { return data_; }
    T* end() const { return data_ + size_; }

    Span<T> subspan(std::size_t offset, std::size_t count) const {
        return Span<T>(data_ + offset, count);
    }
    Span<T> subspan(std::size_t offset) const {
        return Span<T>(data_ + offset, size_ - offset);
    }

private:
    T* data_;
    std::size_t size_;
};

using ByteSpan = Span<const uint8_t>;
using MutableByteSpan = Span<uint8_t>;
using ByteBuffer = std::vector<uint8_t>;

// Big-endian (s390x wire order) load/store helpers. Explicit shifts are
// endian-independent; the compiler lowers them to byte-swap/load ops.
inline uint16_t be_load16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                                 static_cast<uint16_t>(p[1]));
}

inline uint32_t be_load32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint64_t be_load64(const uint8_t* p) {
    return (static_cast<uint64_t>(p[0]) << 56) |
           (static_cast<uint64_t>(p[1]) << 48) |
           (static_cast<uint64_t>(p[2]) << 40) |
           (static_cast<uint64_t>(p[3]) << 32) |
           (static_cast<uint64_t>(p[4]) << 24) |
           (static_cast<uint64_t>(p[5]) << 16) |
           (static_cast<uint64_t>(p[6]) << 8) |
           static_cast<uint64_t>(p[7]);
}

inline void be_store16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>((value >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(value & 0xFF);
}

inline void be_store32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>((value >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((value >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((value >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(value & 0xFF);
}

inline void be_store64(uint8_t* p, uint64_t value) {
    p[0] = static_cast<uint8_t>((value >> 56) & 0xFF);
    p[1] = static_cast<uint8_t>((value >> 48) & 0xFF);
    p[2] = static_cast<uint8_t>((value >> 40) & 0xFF);
    p[3] = static_cast<uint8_t>((value >> 32) & 0xFF);
    p[4] = static_cast<uint8_t>((value >> 24) & 0xFF);
    p[5] = static_cast<uint8_t>((value >> 16) & 0xFF);
    p[6] = static_cast<uint8_t>((value >> 8) & 0xFF);
    p[7] = static_cast<uint8_t>(value & 0xFF);
}

inline std::string to_hex(ByteSpan bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 0x0F];
    }
    return out;
}

inline std::string to_hex(const uint8_t* bytes, std::size_t length) {
    return to_hex(ByteSpan(bytes, length));
}

template <std::size_t N>
inline std::string to_hex(const std::array<uint8_t, N>& bytes) {
    return to_hex(bytes.data(), N);
}

inline std::string to_hex(const std::vector<uint8_t>& bytes) {
    return to_hex(bytes.data(), bytes.size());
}

// Decodes an even-length hex string. Returns false on any invalid character
// or odd length.
inline bool from_hex(const std::string& text, ByteBuffer& out) {
    if (text.size() % 2 != 0) return false;
    out.clear();
    out.reserve(text.size() / 2);
    auto nibble = [](char c, int& value) -> bool {
        if (c >= '0' && c <= '9') { value = c - '0'; return true; }
        if (c >= 'a' && c <= 'f') { value = c - 'a' + 10; return true; }
        if (c >= 'A' && c <= 'F') { value = c - 'A' + 10; return true; }
        return false;
    };
    for (std::size_t i = 0; i < text.size(); i += 2) {
        int hi = 0, lo = 0;
        if (!nibble(text[i], hi) || !nibble(text[i + 1], lo)) return false;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

inline bool constant_time_equal(const uint8_t* a, const uint8_t* b,
                                std::size_t length) {
    uint8_t diff = 0;
    for (std::size_t i = 0; i < length; ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

}  // namespace protvirt
