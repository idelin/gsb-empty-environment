#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace iso9660scan::detail {

struct PairU64Hash {
    std::size_t operator()(const std::pair<std::uint64_t, std::uint64_t>& value) const noexcept {
        std::uint64_t hash = value.first;
        hash ^= value.second + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
        return static_cast<std::size_t>(hash);
    }
};

inline std::uint8_t read_u8(const std::uint8_t* p) { return p[0]; }

inline std::uint16_t read_u16_le(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint16_t read_u16_be(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

inline std::uint32_t read_u32_le(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint32_t read_u32_be(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[3]) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[0]) << 24);
}

// ECMA-119 7.3.3 both-endian 32-bit field: little-endian copy first,
// big-endian copy second (8 bytes on disk).
struct BothU32 {
    std::uint32_t le = 0;
    std::uint32_t be = 0;
    bool mismatch = false;
};

inline BothU32 read_both_u32(const std::uint8_t* p) {
    BothU32 value;
    value.le = read_u32_le(p);
    value.be = read_u32_be(p + 4);
    value.mismatch = value.le != value.be;
    return value;
}

// ECMA-119 7.2.3 both-endian 16-bit field (4 bytes on disk).
struct BothU16 {
    std::uint16_t le = 0;
    std::uint16_t be = 0;
    bool mismatch = false;
};

inline BothU16 read_both_u16(const std::uint8_t* p) {
    BothU16 value;
    value.le = read_u16_le(p);
    value.be = read_u16_be(p + 2);
    value.mismatch = value.le != value.be;
    return value;
}

inline bool in_bounds(std::size_t size, std::uint64_t offset, std::uint64_t length) {
    return offset <= size && length <= static_cast<std::uint64_t>(size) - offset;
}

// Returns a pointer to `length` bytes at absolute `offset`, or nullptr when
// the range is outside the buffer.
inline const std::uint8_t* span_at(const std::vector<std::uint8_t>& image,
                                   std::uint64_t offset, std::size_t length) {
    if (!in_bounds(image.size(), offset, length)) return nullptr;
    return image.data() + static_cast<std::size_t>(offset);
}

inline std::string to_hex(std::uint64_t value, int width = 0) {
    char buffer[32];
    if (width > 0) {
        std::snprintf(buffer, sizeof(buffer), "%0*llx", width,
                      static_cast<unsigned long long>(value));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llx",
                      static_cast<unsigned long long>(value));
    }
    return std::string(buffer);
}

inline std::string to_dec(std::uint64_t value) {
    return std::to_string(value);
}

// Render raw bytes as a mostly printable string with C-style escapes for
// control/non-ASCII bytes.  Used only for evidence/diagnostics.
inline std::string printable_bytes(const std::uint8_t* data, std::size_t length,
                                   std::size_t max_length = 96) {
    std::string out;
    const std::size_t shown = length < max_length ? length : max_length;
    for (std::size_t i = 0; i < shown; ++i) {
        std::uint8_t c = data[i];
        if (c == '\\') out += "\\\\";
        else if (c == '\0') out += "\\0";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c >= 0x20 && c < 0x7f) out.push_back(static_cast<char>(c));
        else {
            char hex[8];
            std::snprintf(hex, sizeof(hex), "\\x%02x", static_cast<unsigned>(c));
            out += hex;
        }
    }
    if (length > shown) out += "...";
    return out;
}

inline std::string printable_string(const std::string& value, std::size_t max_length = 96) {
    return printable_bytes(reinterpret_cast<const std::uint8_t*>(value.data()),
                           value.size(), max_length);
}

inline std::string json_escape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char hex[8];
                    std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned>(c));
                    out += hex;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

// Trim trailing ISO 9660 space padding (0x20) and leading/trailing ASCII
// whitespace for volume identifiers etc.
inline std::string trim_padded(const std::string& value) {
    std::size_t begin = 0;
    while (begin < value.size() && value[begin] == ' ') ++begin;
    std::size_t end = value.size();
    while (end > begin && (value[end - 1] == ' ' || value[end - 1] == '\0')) --end;
    return value.substr(begin, end - begin);
}

// Split a raw path-like byte string on '/' and '\\' separators.  Empty
// segments are preserved by the caller logic as needed.
inline std::vector<std::string> split_segments(const std::string& text) {
    std::vector<std::string> segments;
    std::string current;
    for (char ch : text) {
        if (ch == '/' || ch == '\\') {
            segments.push_back(current);
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    segments.push_back(current);
    return segments;
}

}  // namespace iso9660scan::detail
