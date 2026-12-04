// Internal NDB binary contract shared by the validator and the test
// fixture builder.  This profile follows the [MS-PST] NDB layer layout:
//
//   * HEADER at file offset 0:
//       0x00 u32 magic        = 0x4E444221 ("!BDN" on disk: 21 42 44 4E)
//       0x08 u16 client magic = 0x4D53    ("SM" on disk: 53 4D)
//       0x0A u16 wVer         = 0x0017 ANSI | 0x0018 Unicode
//       0x60 BREF nbtRoot     (8 bytes ANSI / 16 bytes Unicode)
//       0x70 BREF bbtRoot     (8 bytes ANSI / 16 bytes Unicode)
//
//   * BTPAGE is a fixed 512-byte page.  BTENTRY/BBTENTRY/NBTENTRY records
//     are packed from offset 0 with the per-page cbEnt stride.  The four
//     BTPAGE tail bytes sit immediately before the page trailer and are,
//     in order: cEnt (u8), cEntMax (u8), cbEnt (u8), cLevel (u8).
//     The page trailer is 12 bytes (ANSI) / 16 bytes (Unicode); its BID
//     field starts at trailer offset +8.
//
//   * A plain block at offset `ib` carries its data, then a BLOCKTRAILER
//     of 12/16 bytes whose first field is cb (u16 raw data length) and
//     whose BID starts at trailer +8.  The allocated extent is
//     roundUp64(cb + trailerSize).
//
//   * XBLOCK  : btype=0x01, cLevel=0x01, cEnt(u16), lcbTotal(u32),
//               then cEnt BREFs (child data blocks).
//     XXBLOCK : btype=0x01, cLevel=0x02, cEnt(u16), lcbTotal(u32),
//               then cEnt BIDs (referencing XBLOCK blocks via the BBT).

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace pst::ndb::detail {

constexpr std::uint32_t kMagicBdn = 0x4E444221u;
constexpr std::uint16_t kMagicClientSm = 0x4D53u;
constexpr std::uint16_t kVersionAnsi = 0x0017u;
constexpr std::uint16_t kVersionUnicode = 0x0018u;

constexpr std::size_t kHeaderSize = 512;
constexpr std::size_t kMagicOffset = 0;
constexpr std::size_t kClientMagicOffset = 8;
constexpr std::size_t kVersionOffset = 10;
constexpr std::size_t kRootNbtBrefOffset = 0x60;
constexpr std::size_t kRootBbtBrefOffset = 0x70;

constexpr std::size_t kPageSize = 512;
constexpr std::size_t kPageTailBytes = 4;
constexpr std::size_t kBlockAlign = 64;
constexpr std::uint8_t kBlockTypeIndirect = 0x01;
constexpr std::uint8_t kLevelXBlock = 0x01;
constexpr std::uint8_t kLevelXxBlock = 0x02;

constexpr std::uint16_t kBlockSig = 0x5053u;  // "SP" marker, not CRC signed

struct Profile {
    std::uint16_t version = kVersionUnicode;
    bool unicode = true;
    unsigned idBytes = 8;        // BID / IB width
    unsigned brefBytes = 16;     // idBytes (bid) + idBytes (ib)
    unsigned trailerBytes = 16;  // BLOCKTRAILER / PAGETRAILER size
    std::size_t entryCapacity = 488;  // declared rgEntries bytes

    static Profile forVersion(std::uint16_t version) {
        Profile p;
        p.version = version;
        p.unicode = (version == kVersionUnicode);
        p.idBytes = p.unicode ? 8u : 4u;
        p.brefBytes = p.idBytes * 2u;
        p.trailerBytes = p.unicode ? 16u : 12u;
        p.entryCapacity = p.unicode ? 488u : 496u;
        return p;
    }

    std::size_t tailMetaOffset() const {
        return kPageSize - trailerBytes - kPageTailBytes;
    }
    std::size_t trailerOffset() const { return kPageSize - trailerBytes; }

    // NBT keys are always 32-bit NIDs; Unicode entries add 4 bytes of
    // alignment padding before the 64-bit BREF.
    std::size_t nbtRefOffset() const { return unicode ? 8u : 4u; }
    std::size_t nbtStride() const { return unicode ? 32u : (4u + brefBytes); }
    std::size_t bbtStride() const { return idBytes + brefBytes; }
};

inline std::uint16_t readU16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

inline std::uint32_t readU32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t readU64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return v;
}

inline void writeU16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFFu);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

inline void writeU32(std::uint8_t* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
    }
}

inline void writeU64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFull);
    }
}

inline std::uint64_t readId(const std::uint8_t* p, unsigned width) {
    return width == 8 ? readU64(p) : static_cast<std::uint64_t>(readU32(p));
}

inline void writeId(std::uint8_t* p, unsigned width, std::uint64_t value) {
    if (width == 8) {
        writeU64(p, value);
    } else {
        writeU32(p, static_cast<std::uint32_t>(value));
    }
}

// Bounds-checked view over the immutable image.
struct ImageView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    bool within(std::size_t offset, std::size_t length) const {
        return offset <= size && length <= size - offset;
    }

    std::uint16_t u16(std::size_t offset) const {
        return readU16(data + offset);
    }
    std::uint32_t u32(std::size_t offset) const {
        return readU32(data + offset);
    }
    std::uint64_t u64(std::size_t offset) const {
        return readU64(data + offset);
    }
    std::uint64_t id(std::size_t offset, const Profile& profile) const {
        return readId(data + offset, profile.idBytes);
    }
    std::uint8_t byte(std::size_t offset) const { return data[offset]; }
};

struct Bref {
    std::uint64_t bid = 0;
    std::uint64_t ib = 0;
};

inline Bref readBref(const ImageView& image, std::size_t offset,
                     const Profile& profile) {
    return Bref{image.id(offset, profile),
                image.id(offset + profile.idBytes, profile)};
}

struct Range {
    std::uint64_t start = 0;
    std::uint64_t length = 0;
};

inline bool checkedAddU64(std::uint64_t a, std::uint64_t b,
                          std::uint64_t& result) {
    if (b > std::numeric_limits<std::uint64_t>::max() - a) {
        return false;
    }
    result = a + b;
    return true;
}

inline bool checkedMulSize(std::size_t a, std::size_t b, std::size_t& result) {
    if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) {
        return false;
    }
    result = a * b;
    return true;
}

inline std::uint64_t alignUp64(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

// One physical extent claimed by a parsed object, used for the global
// out-of-bounds / illegal-overlap analysis.
struct ExtentRecord {
    Range range;
    const char* kind = "";  // "HEADER", "BBT-PAGE", "NBT-PAGE", "BLOCK"
    std::uint64_t ownerBid = 0;
    std::uint64_t location = 0;
};

}  // namespace pst::ndb::detail
