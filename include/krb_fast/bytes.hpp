#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace krb_fast {

using Bytes = std::vector<std::uint8_t>;

// Non-owning view over a byte range.
class ByteSpan {
public:
    ByteSpan() : data_(nullptr), size_(0) {}
    ByteSpan(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    template <class Alloc>
    ByteSpan(const std::vector<std::uint8_t, Alloc>& v)
        : data_(v.empty() ? nullptr : v.data()), size_(v.size()) {}
    ByteSpan(const std::string& s)
        : data_(reinterpret_cast<const std::uint8_t*>(s.data())), size_(s.size()) {}
    ByteSpan(const char* s)
        : data_(reinterpret_cast<const std::uint8_t*>(s)),
          size_(s == nullptr ? 0 : std::strlen(s)) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    const std::uint8_t& operator[](std::size_t i) const { return data_[i]; }

    ByteSpan subspan(std::size_t offset) const {
        return offset >= size_ ? ByteSpan() : ByteSpan(data_ + offset, size_ - offset);
    }
    ByteSpan subspan(std::size_t offset, std::size_t length) const {
        if (offset >= size_) return ByteSpan();
        std::size_t available = size_ - offset;
        if (length > available) length = available;
        return ByteSpan(data_ + offset, length);
    }

    bool equals(ByteSpan other) const {
        if (size_ != other.size_) return false;
        if (size_ == 0) return true;
        return std::memcmp(data_, other.data_, size_) == 0;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

inline Bytes toBytes(ByteSpan span) {
    return Bytes(span.data(), span.data() + span.size());
}

inline Bytes bytesFromString(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

inline std::string stringFromBytes(ByteSpan b) {
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

inline Bytes concatBytes(std::initializer_list<ByteSpan> parts) {
    std::size_t total = 0;
    for (ByteSpan p : parts) total += p.size();
    Bytes out;
    out.reserve(total);
    for (ByteSpan p : parts) out.insert(out.end(), p.data(), p.data() + p.size());
    return out;
}

// Constant-time equality for MAC/checksum comparisons.
inline bool constantTimeEqual(ByteSpan a, ByteSpan b) {
    if (a.size() != b.size()) return false;
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

inline std::string toHex(ByteSpan b) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.resize(b.size() * 2);
    for (std::size_t i = 0; i < b.size(); ++i) {
        out[2 * i] = digits[(b[i] >> 4) & 0x0F];
        out[2 * i + 1] = digits[b[i] & 0x0F];
    }
    return out;
}

inline std::uint32_t loadBe32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void storeBe32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    p[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    p[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    p[3] = static_cast<std::uint8_t>(value & 0xFF);
}

inline std::uint32_t loadBe16(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 8) | static_cast<std::uint32_t>(p[1]);
}

}  // namespace krb_fast
