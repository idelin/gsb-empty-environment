// Bounds-checked big-endian reader and overflow-safe arithmetic helpers.
// All parsing in somgate goes through this module; no raw pointer indexing
// of the image is allowed outside it.

#pragma once

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>

namespace somgate::detail {

constexpr std::uint64_t kNoIndex = UINT64_MAX;

inline bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a > UINT64_MAX - b) {
        return false;
    }
    out = a + b;
    return true;
}

inline bool checked_mul(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a != 0 && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

/// True when [offset, offset+length) is fully inside a buffer of `size`.
inline bool range_fits(std::uint64_t offset, std::uint64_t length,
                       std::uint64_t size) {
    return offset <= size && length <= size - offset;
}

/// A non-owning view over the audited image with checked accessors.
class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(static_cast<std::uint64_t>(size)) {}

    std::uint64_t size() const noexcept { return size_; }
    const std::uint8_t* data() const noexcept { return data_; }

    bool fits(std::uint64_t offset, std::uint64_t length) const {
        return range_fits(offset, length, size_);
    }

    bool u8(std::uint64_t offset, std::uint8_t& value) const {
        if (!fits(offset, 1)) {
            return false;
        }
        value = data_[static_cast<std::size_t>(offset)];
        return true;
    }

    bool u16be(std::uint64_t offset, std::uint16_t& value) const {
        if (!fits(offset, 2)) {
            return false;
        }
        const std::uint8_t* p = data_ + offset;
        value = static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                           static_cast<std::uint16_t>(p[1]));
        return true;
    }

    bool u32be(std::uint64_t offset, std::uint32_t& value) const {
        if (!fits(offset, 4)) {
            return false;
        }
        const std::uint8_t* p = data_ + offset;
        value = (static_cast<std::uint32_t>(p[0]) << 24) |
                (static_cast<std::uint32_t>(p[1]) << 16) |
                (static_cast<std::uint32_t>(p[2]) << 8) |
                static_cast<std::uint32_t>(p[3]);
        return true;
    }

    /// Direct pointer to `length` bytes; valid only when fits() is true.
    const std::uint8_t* bytes(std::uint64_t offset, std::uint64_t length) const {
        if (!fits(offset, length)) {
            return nullptr;
        }
        return data_ + static_cast<std::size_t>(offset);
    }

    /// Copy a bounded, NUL-terminated-ish string view for diagnostics.
    std::string bytes_as_string(std::uint64_t offset, std::uint64_t length) const {
        const std::uint8_t* p = bytes(offset, length);
        if (p == nullptr) {
            return {};
        }
        return std::string(reinterpret_cast<const char*>(p),
                           static_cast<std::size_t>(length));
    }

private:
    const std::uint8_t* data_;
    std::uint64_t size_;
};

/// JSON string escaping (RFC 8259 subset sufficient for diagnostics).
inline std::string json_escape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (char ch : input) {
        auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

inline std::string to_hex(std::uint64_t value) {
    char buf[19];
    std::snprintf(buf, sizeof(buf), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buf);
}

} // namespace somgate::detail
