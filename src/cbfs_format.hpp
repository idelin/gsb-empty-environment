// Internal CBFS on-flash layout constants and safe decoding helpers.
// All CBFS metadata is big-endian on flash regardless of host architecture.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace cbfs_audit::detail {

// Master header magic values (decoded as big-endian u32).
constexpr std::uint32_t kMasterMagicModern = 0x4C415241u;   // "LARA"
constexpr std::uint32_t kMasterMagicLegacy = 0x4F524243u;   // "ORBC"

// Accepted master header versions.
constexpr std::uint32_t kModernHeaderVersionV1 = 0x31100711u;
constexpr std::uint32_t kModernHeaderVersionV2 = 0x32100711u;
constexpr std::uint32_t kLegacyHeaderVersion1 = 0x31313131u; // ASCII "1111"

// cbfs_file magic: exactly the 8 bytes "LARCHIVE" (no NUL in the field).
constexpr char kFileMagic[8] = {'L', 'A', 'R', 'C', 'H', 'I', 'V', 'E'};

constexpr std::size_t kMasterHeaderSize = 32;  // 8 x u32
constexpr std::size_t kFileHeaderSize = 24;    // magic[8] + 4 x u32
constexpr std::size_t kAttributeHeaderSize = 8; // tag u32 + len u32
constexpr std::size_t kStageHeaderSize = 28;   // u32 + u64 + u64 + u32 + u32
constexpr std::size_t kAttributeAlign = 4;

// Attribute tags are 4CC-style big-endian values. Our own samples use the
// canonical "COMP" tag; the alternate upstream encoding observed in
// third-party CBFS parsers is accepted as well.
constexpr std::uint32_t kAttrTagCompression = 0x434F4D50u;          // "COMP"
constexpr std::uint32_t kAttrTagCompressionAlt = 0x42435A4Cu;

// CBFS file types (subset relevant to the auditor).
constexpr std::uint32_t kFileTypeNull = 0x01;
constexpr std::uint32_t kFileTypeBootblock = 0x02;
constexpr std::uint32_t kFileTypeCbfsHeader = 0x03;
constexpr std::uint32_t kFileTypeStage = 0x20;
constexpr std::uint32_t kFileTypeSelf = 0x21;
constexpr std::uint32_t kFileTypePayload = 0x22;
constexpr std::uint32_t kFileTypeOptionRom = 0x30;
constexpr std::uint32_t kFileTypeRaw = 0x50;

// Compression algorithms (current CBFS numbering).
constexpr std::uint32_t kCompressionNone = 0;
constexpr std::uint32_t kCompressionLzma = 1;
constexpr std::uint32_t kCompressionLz4 = 2;
constexpr std::uint32_t kCompressionZstd = 3;

inline std::uint32_t readBe32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t readBe64(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(readBe32(p)) << 32) |
           static_cast<std::uint64_t>(readBe32(p + 4));
}

inline void writeBe32(std::uint8_t* p, std::uint32_t value) noexcept {
    p[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void writeBe64(std::uint8_t* p, std::uint64_t value) noexcept {
    writeBe32(p, static_cast<std::uint32_t>((value >> 32) & 0xFFFFFFFFu));
    writeBe32(p + 4, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
}

// Checked saturating-free addition. Returns false on overflow.
inline bool checkedAddU64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) noexcept {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    out = a + b;
    return true;
}

// Round value up to the next multiple of alignment (alignment >= 1).
inline bool alignUpChecked(std::uint64_t value, std::uint64_t alignment,
                           std::uint64_t& out) noexcept {
    if (alignment == 0) {
        return false;
    }
    const std::uint64_t remainder = value % alignment;
    const std::uint64_t padding = (alignment - remainder) % alignment;
    return checkedAddU64(value, padding, out);
}

// Emulate uint32_t alignment rounding the way a 32-bit CBFS walker would,
// wrapping at 2^32. Only used to detect parser-width regressions.
inline std::uint32_t alignUpU32Wrap(std::uint32_t value, std::uint32_t alignment) noexcept {
    if (alignment == 0) {
        return value;
    }
    if ((alignment & (alignment - 1u)) == 0) {
        return static_cast<std::uint32_t>((value + (alignment - 1u)) & ~(alignment - 1u));
    }
    std::uint64_t rounded = 0;
    if (!alignUpChecked(static_cast<std::uint64_t>(value), alignment, rounded)) {
        return value;
    }
    return static_cast<std::uint32_t>(rounded & 0xFFFFFFFFULL);
}

// Half-open interval overlap test: [aStart, aEnd) vs [bStart, bEnd).
inline bool intervalsOverlap(std::uint64_t aStart, std::uint64_t aEnd,
                             std::uint64_t bStart, std::uint64_t bEnd) noexcept {
    if (aEnd <= aStart || bEnd <= bStart) {
        return false;
    }
    return aStart < bEnd && bStart < aEnd;
}

} // namespace cbfs_audit::detail
