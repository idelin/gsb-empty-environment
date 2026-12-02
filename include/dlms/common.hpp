#pragma once

// Core value types, error model and byte helpers for the zero-dependency
// DLMS/COSEM HLS-GMAC (IEC 62056, authentication mechanism 5) verification
// library. Only the C++17 standard library is used.

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace dlms {

using Bytes = std::vector<std::uint8_t>;

// Non-owning view over a contiguous byte range. The library never retains a
// ByteView beyond the call that receives it.
class ByteView {
public:
    ByteView() = default;

    ByteView(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    ByteView(const Bytes& bytes) : data_(bytes.data()), size_(bytes.size()) {}

    template <std::size_t N>
    ByteView(const std::array<std::uint8_t, N>& array) : data_(array.data()), size_(N) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    std::uint8_t operator[](std::size_t index) const { return data_[index]; }

    const std::uint8_t* begin() const { return data_; }
    const std::uint8_t* end() const { return data_ + size_; }

    ByteView sub(std::size_t offset, std::size_t length) const {
        return ByteView(data_ + offset, length);
    }

    ByteView from(std::size_t offset) const {
        return ByteView(data_ + offset, size_ - offset);
    }

    Bytes to_bytes() const { return Bytes(data_, data_ + size_); }

    bool equals(ByteView other) const {
        if (size_ != other.size_) return false;
        for (std::size_t i = 0; i < size_; ++i) {
            if (data_[i] != other.data_[i]) return false;
        }
        return true;
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

inline bool operator==(ByteView a, ByteView b) { return a.equals(b); }
inline bool operator!=(ByteView a, ByteView b) { return !a.equals(b); }

// ---------------------------------------------------------------------------
// Big-endian (A-XDR / DLMS network order) helpers
// ---------------------------------------------------------------------------

inline std::uint16_t read_be16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t read_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void write_be16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

inline void write_be32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

inline Bytes be32_bytes(std::uint32_t value) {
    Bytes out;
    write_be32(out, value);
    return out;
}

// ---------------------------------------------------------------------------
// Hex helpers (used by diagnostics, tests and the persistent IC store)
// ---------------------------------------------------------------------------

std::string hex_encode(ByteView bytes, bool uppercase = true);
std::string hex_encode(const Bytes& bytes, bool uppercase = true);

// Decodes hexadecimal text. Whitespace is ignored; an optional "0x"/"0X"
// prefix on the whole string is accepted. Returns false on odd length or a
// non-hexadecimal character.
bool hex_decode(const std::string& text, Bytes& out);

Bytes hex_decode_or_empty(const std::string& text);

// ---------------------------------------------------------------------------
// Protocol limits mandated by the task / DLMS security profile
// ---------------------------------------------------------------------------

constexpr std::size_t kSystemTitleSize = 8;
constexpr std::size_t kInvocationCounterSize = 4;
constexpr std::size_t kGcmIvSize = 12;       // 8-byte System Title + 4-byte IC
constexpr std::size_t kGmacTagSize = 12;      // DLMS truncates GCM tags to 12 octets
constexpr std::size_t kMinChallengeSize = 8;
constexpr std::size_t kMaxChallengeSize = 64;
constexpr std::uint32_t kIcSaturation = 0xFFFFFFFFu;

}  // namespace dlms
