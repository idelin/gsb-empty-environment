#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace bacnet::clause24 {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

// Non-owning contiguous byte view (C++17 has no std::span).
class ByteView {
public:
    ByteView() : data_(nullptr), size_(0) {}
    ByteView(const Byte* data, std::size_t size) : data_(data), size_(size) {}
    ByteView(const Bytes& bytes) : data_(bytes.data()), size_(bytes.size()) {}
    template <std::size_t N>
    ByteView(const std::array<Byte, N>& array) : data_(array.data()), size_(N) {}

    const Byte* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    const Byte& operator[](std::size_t index) const { return data_[index]; }
    const Byte* begin() const { return data_; }
    const Byte* end() const { return data_ + size_; }

    ByteView subview(std::size_t offset, std::size_t length) const {
        return ByteView(data_ + offset, length);
    }

private:
    const Byte* data_;
    std::size_t size_;
};

// Big-endian (network byte order) primitive encoders.
inline void putU8(Bytes& out, std::uint8_t value) { out.push_back(value); }

inline void putU16BE(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<Byte>((value >> 8) & 0xFFu));
    out.push_back(static_cast<Byte>(value & 0xFFu));
}

inline void putU32BE(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<Byte>((value >> 24) & 0xFFu));
    out.push_back(static_cast<Byte>((value >> 16) & 0xFFu));
    out.push_back(static_cast<Byte>((value >> 8) & 0xFFu));
    out.push_back(static_cast<Byte>(value & 0xFFu));
}

inline std::uint16_t getU16BE(const Byte* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t getU32BE(const Byte* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

// Bounds-checked sequential big-endian reader.  A failed read latches the
// failure and keeps the reader in a state where every subsequent read fails.
class ByteReader {
public:
    explicit ByteReader(ByteView view)
        : begin_(view.data()), end_(view.data() + view.size()), cur_(view.data()) {}
    ByteReader(const Byte* data, std::size_t size)
        : begin_(data), end_(data + size), cur_(data) {}

    bool failed() const { return failed_; }
    bool ok() const { return !failed_; }
    std::size_t remaining() const {
        return failed_ ? 0 : static_cast<std::size_t>(end_ - cur_);
    }
    const Byte* current() const { return cur_; }
    std::size_t offset() const { return static_cast<std::size_t>(cur_ - begin_); }

    Byte readU8() {
        if (remaining() < 1) { failed_ = true; return 0; }
        return *cur_++;
    }

    std::uint16_t readU16BE() {
        if (remaining() < 2) { failed_ = true; return 0; }
        std::uint16_t value = getU16BE(cur_);
        cur_ += 2;
        return value;
    }

    std::uint32_t readU32BE() {
        if (remaining() < 4) { failed_ = true; return 0; }
        std::uint32_t value = getU32BE(cur_);
        cur_ += 4;
        return value;
    }

    ByteView readBytes(std::size_t length) {
        if (length > remaining()) { failed_ = true; return ByteView(); }
        ByteView result(cur_, length);
        cur_ += length;
        return result;
    }

private:
    const Byte* begin_;
    const Byte* end_;
    const Byte* cur_;
    bool failed_ = false;
};

// Constant-time byte-array comparison.  The accumulation has no data
// dependent branch and the function never returns early.
inline bool constantTimeEqual(const Byte* a, const Byte* b, std::size_t length) {
    Byte difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<Byte>(difference ^ static_cast<Byte>(a[i] ^ b[i]));
    }
    return difference == 0;
}

template <std::size_t N>
inline bool constantTimeEqual(const std::array<Byte, N>& a,
                              const std::array<Byte, N>& b) {
    return constantTimeEqual(a.data(), b.data(), N);
}

inline Bytes bytesFromHex(const char* hex) {
    Bytes out;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (const char* p = hex; *p && p[1]; p += 2) {
        int hi = nibble(p[0]);
        int lo = nibble(p[1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<Byte>((hi << 4) | lo));
    }
    return out;
}

inline std::string toHex(ByteView data) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(data.size() * 2);
    for (std::size_t i = 0; i < data.size(); ++i) {
        result[2 * i] = digits[(data[i] >> 4) & 0x0Fu];
        result[2 * i + 1] = digits[data[i] & 0x0Fu];
    }
    return result;
}

} // namespace bacnet::clause24
