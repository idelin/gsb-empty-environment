#pragma once

#include <openexr_guard/openexr_guard.hpp>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace openexr_guard::detail {

// ---------------------------------------------------------------------------
// On-disk constants (OpenEXR file layout, little-endian)
// ---------------------------------------------------------------------------

constexpr std::uint32_t kMagicValue = 0x01312F76u; // bytes: 76 2F 31 01
constexpr std::uint8_t kMagicBytes[4] = {0x76u, 0x2Fu, 0x31u, 0x01u};

constexpr std::uint32_t kVersionNumberMask = 0x000000FFu;
constexpr std::uint32_t kFlagTiled = 0x00000200u;     // bit 9
constexpr std::uint32_t kFlagLongNames = 0x00000400u; // bit 10
constexpr std::uint32_t kFlagNonImage = 0x00000800u;  // bit 11
constexpr std::uint32_t kFlagMultiPart = 0x00001000u; // bit 12
constexpr std::uint32_t kFlagDeep = 0x00002000u;      // bit 13
constexpr std::uint32_t kKnownFlags =
    kFlagTiled | kFlagLongNames | kFlagNonImage | kFlagMultiPart | kFlagDeep;

constexpr std::uint32_t kCurrentFormatVersion = 2;

constexpr int kPixelTypeUint = 0;
constexpr int kPixelTypeHalf = 1;
constexpr int kPixelTypeFloat = 2;

constexpr int kLevelOne = 0;
constexpr int kLevelMipmap = 1;
constexpr int kLevelRipmap = 2;

constexpr std::size_t kMaxFindings = 4096;

// ---------------------------------------------------------------------------
// Bounds-checked little-endian reader over a caller-owned buffer
// ---------------------------------------------------------------------------

class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }

    bool readU8(std::size_t offset, std::uint8_t& value) const {
        if (offset >= size_) return false;
        value = data_[offset];
        return true;
    }

    bool readU32(std::size_t offset, std::uint32_t& value) const {
        if (offset > size_ || size_ - offset < 4) return false;
        value = static_cast<std::uint32_t>(data_[offset]) |
                (static_cast<std::uint32_t>(data_[offset + 1]) << 8) |
                (static_cast<std::uint32_t>(data_[offset + 2]) << 16) |
                (static_cast<std::uint32_t>(data_[offset + 3]) << 24);
        return true;
    }

    bool readI32(std::size_t offset, std::int32_t& value) const {
        std::uint32_t raw = 0;
        if (!readU32(offset, raw)) return false;
        std::memcpy(&value, &raw, sizeof(value));
        return true;
    }

    bool readU64(std::size_t offset, std::uint64_t& value) const {
        if (offset > size_ || size_ - offset < 8) return false;
        std::uint64_t result = 0;
        for (int i = 0; i < 8; ++i) {
            result |= static_cast<std::uint64_t>(data_[offset + i]) << (8 * i);
        }
        value = result;
        return true;
    }

    /// Read a NUL-terminated string starting at @p offset. The terminating
    /// NUL must exist inside the buffer. On success @p after receives the
    /// offset immediately after the NUL.
    bool readCString(std::size_t offset, std::string& out,
                     std::size_t& after) const {
        std::size_t end = offset;
        while (end < size_ && data_[end] != 0) ++end;
        if (end >= size_) return false; // unterminated
        out.assign(reinterpret_cast<const char*>(data_ + offset),
                   end - offset);
        after = end + 1;
        return true;
    }

    bool readBytes(std::size_t offset, std::size_t length,
                   std::vector<std::uint8_t>& out) const {
        if (offset > size_ || size_ - offset < length) return false;
        out.assign(data_ + offset, data_ + offset + length);
        return true;
    }

    /// View of a byte range without copying (returns false on overflow).
    bool span(std::size_t offset, std::size_t length,
              const std::uint8_t*& out) const {
        if (offset > size_ || size_ - offset < length) return false;
        out = data_ + offset;
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

// ---------------------------------------------------------------------------
// Parsed header structures
// ---------------------------------------------------------------------------

struct Attribute {
    std::string name;
    std::string type;
    std::int32_t declaredSize = 0;
    std::size_t nameOffset = 0;
    std::size_t typeOffset = 0;
    std::size_t sizeOffset = 0;
    std::size_t valueOffset = 0;
    std::vector<std::uint8_t> value;
};

struct HeaderData {
    std::vector<Attribute> attributes;
    std::size_t startOffset = 0;
    std::size_t endOffset = 0; ///< after the terminating NUL
};

struct ChannelInfo {
    std::string name;
    int pixelType = kPixelTypeHalf;
    std::uint64_t bytesPerPixel = 2;
    std::int32_t xSampling = 1;
    std::int32_t ySampling = 1;
};

struct ChannelList {
    std::vector<ChannelInfo> channels;
    bool valid = false;
};

struct TileDescriptor {
    std::int32_t xSize = 0;
    std::int32_t ySize = 0;
    std::uint8_t levelMode = kLevelOne;
    std::uint8_t roundingMode = 0;
    bool valid = false;
};

enum class PartKind {
    Unknown,
    Scanline,
    Tiled,
    DeepScanline,
    DeepTile
};

// ---------------------------------------------------------------------------
// Overflow-safe geometry helpers
// ---------------------------------------------------------------------------

/// width = hi - lo + 1 computed in unsigned 64-bit; returns false if the
/// ordered span cannot be represented (it always fits in uint64 for int32
/// bounds, but the ordering check is the caller's responsibility).
inline bool windowSpan(std::int32_t lo, std::int32_t hi,
                       std::uint64_t& span) {
    if (hi < lo) return false;
    // Compute the difference in signed 64-bit first: two int32 values differ
    // by at most 2^32-1, so this is exact even when coordinates are negative
    // (e.g. INT_MIN..INT_MAX spans exactly 2^32).
    const std::int64_t signedSpan =
        static_cast<std::int64_t>(hi) - static_cast<std::int64_t>(lo) + 1;
    span = static_cast<std::uint64_t>(signedSpan);
    return true;
}

inline bool checkedMulU64(std::uint64_t a, std::uint64_t b,
                          std::uint64_t& product) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return false;
    }
    product = a * b;
    return true;
}

/// ceil(a / b) with b > 0, overflow-safe for the ranges used here.
inline bool ceilDivU64(std::uint64_t a, std::uint64_t b,
                       std::uint64_t& result) {
    if (b == 0) return false;
    if (a > std::numeric_limits<std::uint64_t>::max() - (b - 1)) {
        // Extremely large; fall back to the mathematical result via division.
        result = a / b + (a % b != 0 ? 1 : 0);
        return true;
    }
    result = (a + b - 1) / b;
    return true;
}

/// ceil(base / 2^level) by repeated halving (avoids shift overflow and
/// matches OpenEXR level dimension rounding).
inline std::uint64_t levelDimension(std::uint64_t base, int level) {
    std::uint64_t value = base;
    for (int i = 0; i < level && value > 1; ++i) {
        value = (value + 1) / 2;
    }
    return value;
}

inline std::uint64_t bytesPerPixelForType(int pixelType) {
    switch (pixelType) {
    case kPixelTypeUint:  return 4;
    case kPixelTypeHalf:  return 2;
    case kPixelTypeFloat: return 4;
    default:              return 0;
    }
}

} // namespace openexr_guard::detail
