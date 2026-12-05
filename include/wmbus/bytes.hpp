#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace wmbus {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

// Non-owning view over a contiguous byte buffer. C++17 has no std::span.
class ByteView {
public:
    ByteView() = default;

    ByteView(const Byte* data, std::size_t size) : data_(data), size_(size) {}

    explicit ByteView(const Bytes& buffer)
        : data_(buffer.empty() ? nullptr : buffer.data()), size_(buffer.size()) {}

    template <std::size_t N>
    explicit ByteView(const std::array<Byte, N>& array) : data_(array.data()), size_(N) {}

    const Byte& operator[](std::size_t index) const { return data_[index]; }

    const Byte* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    const Byte* begin() const { return data_; }
    const Byte* end() const { return data_ + size_; }

    ByteView slice(std::size_t offset, std::size_t length) const {
        return ByteView(data_ + offset, length);
    }

    ByteView prefix(std::size_t length) const { return ByteView(data_, length); }

    ByteView suffix(std::size_t length) const {
        return ByteView(data_ + size_ - length, length);
    }

private:
    const Byte* data_ = nullptr;
    std::size_t size_ = 0;
};

inline void appendBytes(Bytes& out, const Byte* data, std::size_t length) {
    if (length == 0) {
        return;
    }
    out.insert(out.end(), data, data + length);
}

inline void appendBytes(Bytes& out, const Bytes& input) {
    appendBytes(out, input.data(), input.size());
}

inline void appendBe16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<Byte>((value >> 8) & 0xFFu));
    out.push_back(static_cast<Byte>(value & 0xFFu));
}

inline void appendBe32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<Byte>((value >> 24) & 0xFFu));
    out.push_back(static_cast<Byte>((value >> 16) & 0xFFu));
    out.push_back(static_cast<Byte>((value >> 8) & 0xFFu));
    out.push_back(static_cast<Byte>(value & 0xFFu));
}

inline std::uint16_t readBe16(const Byte* p) {
    return static_cast<std::uint16_t>((static_cast<unsigned>(p[0]) << 8) |
                                      static_cast<unsigned>(p[1]));
}

inline std::uint32_t readBe32(const Byte* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void writeBe16(Byte* p, std::uint16_t value) {
    p[0] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[1] = static_cast<Byte>(value & 0xFFu);
}

inline void writeBe32(Byte* p, std::uint32_t value) {
    p[0] = static_cast<Byte>((value >> 24) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[2] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[3] = static_cast<Byte>(value & 0xFFu);
}

// Constant-time byte-string comparison; length leakage only via the length argument.
inline bool constantTimeEqual(const Byte* a, const Byte* b, std::size_t length) {
    Byte diff = 0;
    for (std::size_t i = 0; i < length; ++i) {
        diff = static_cast<Byte>(diff ^ static_cast<Byte>(a[i] ^ b[i]));
    }
    return diff == 0;
}

inline bool constantTimeEqual(ByteView a, ByteView b) {
    if (a.size() != b.size()) {
        return false;
    }
    return constantTimeEqual(a.data(), b.data(), a.size());
}

inline const char* hexDigits() {
    static const char digits[] = "0123456789abcdef";
    return digits;
}

inline std::string toHex(ByteView data) {
    std::string result;
    result.resize(data.size() * 2);
    const char* digits = hexDigits();
    for (std::size_t i = 0; i < data.size(); ++i) {
        result[i * 2] = digits[(data[i] >> 4) & 0x0Fu];
        result[i * 2 + 1] = digits[data[i] & 0x0Fu];
    }
    return result;
}

inline std::string toHex(const Bytes& data) {
    return toHex(ByteView(data));
}

// Parses a hex string (optional 0x prefix, optional whitespace ignored).
// Returns an empty vector and sets *ok to false on malformed input.
inline Bytes fromHex(const std::string& text, bool* ok = nullptr) {
    Bytes result;
    int highNibble = -1;
    for (char raw : text) {
        char c = raw;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            continue;
        }
        if (c == '0' && highNibble < 0) {
            // Could be the start of a "0x" prefix; handled when 'x' follows.
        }
        int nibble = -1;
        if (c >= '0' && c <= '9') {
            nibble = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            nibble = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            nibble = c - 'A' + 10;
        } else if (c == 'x' || c == 'X') {
            if (highNibble == 0) {
                highNibble = -1;
                continue;
            }
        }
        if (nibble < 0) {
            if (ok != nullptr) {
                *ok = false;
            }
            return Bytes();
        }
        if (highNibble < 0) {
            highNibble = nibble;
        } else {
            result.push_back(static_cast<Byte>((highNibble << 4) | nibble));
            highNibble = -1;
        }
    }
    if (highNibble >= 0) {
        if (ok != nullptr) {
            *ok = false;
        }
        return Bytes();
    }
    if (ok != nullptr) {
        *ok = true;
    }
    return result;
}

// Bounds-checked sequential reader used by the frame parser.
class Reader {
public:
    explicit Reader(ByteView view) : view_(view) {}

    std::size_t position() const { return pos_; }
    std::size_t remaining() const { return view_.size() - pos_; }
    bool exhausted() const { return pos_ >= view_.size(); }
    bool failed() const { return failed_; }

    bool ensure(std::size_t count) {
        if (failed_ || remaining() < count) {
            failed_ = true;
            return false;
        }
        return true;
    }

    Byte readU8() {
        if (!ensure(1)) {
            return 0;
        }
        return view_[pos_++];
    }

    std::uint16_t readBe16() {
        if (!ensure(2)) {
            return 0;
        }
        std::uint16_t value = wmbus::readBe16(view_.data() + pos_);
        pos_ += 2;
        return value;
    }

    std::uint32_t readBe32() {
        if (!ensure(4)) {
            return 0;
        }
        std::uint32_t value = wmbus::readBe32(view_.data() + pos_);
        pos_ += 4;
        return value;
    }

    const Byte* readBytes(std::size_t count) {
        if (!ensure(count)) {
            return nullptr;
        }
        const Byte* pointer = view_.data() + pos_;
        pos_ += count;
        return pointer;
    }

    Bytes readByteVector(std::size_t count) {
        const Byte* pointer = readBytes(count);
        if (pointer == nullptr) {
            return Bytes();
        }
        return Bytes(pointer, pointer + count);
    }

    ByteView remainingView() const { return view_.slice(pos_, remaining()); }

private:
    ByteView view_;
    std::size_t pos_ = 0;
    bool failed_ = false;
};

// Simple append-only byte writer.
class Writer {
public:
    Bytes take() { return std::move(buffer_); }
    const Bytes& buffer() const { return buffer_; }
    std::size_t size() const { return buffer_.size(); }

    void writeU8(Byte value) { buffer_.push_back(value); }

    void writeBe16(std::uint16_t value) { wmbus::appendBe16(buffer_, value); }

    void writeBe32(std::uint32_t value) { wmbus::appendBe32(buffer_, value); }

    void writeBytes(const Byte* data, std::size_t length) {
        wmbus::appendBytes(buffer_, data, length);
    }

    void writeBytes(const Bytes& data) { wmbus::appendBytes(buffer_, data); }

    void writeView(ByteView view) { writeBytes(view.data(), view.size()); }

    Byte* patchPointer(std::size_t offset) { return buffer_.data() + offset; }

private:
    Bytes buffer_;
};

} // namespace wmbus
