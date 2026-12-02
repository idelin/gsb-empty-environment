#ifndef JFSVERIFY_XAD_HPP
#define JFSVERIFY_XAD_HPP

#include <cstdint>
#include <string>

namespace jfsverify {

// On-disk sizes and limits (fs/jfs/jfs_xtree.h).
constexpr std::size_t kXadSize = 16;
constexpr std::size_t kXtHeaderSize = 32;

// xtroot_t / xtpage_t are unions of { struct xtheader header; xad_t xad[N]; }.
// The 32-byte header aliases xad slots 0 and 1, so real entries start at
// slot index 2.
constexpr std::uint16_t kXtEntryStart = 2;
constexpr std::uint16_t kXtRootMaxSlot = 18;
constexpr std::uint16_t kXtPageMaxSlot = 256;
constexpr std::size_t kXtRootBytes = kXtRootMaxSlot * kXadSize;   // 288
constexpr std::size_t kXtPageBytes = kXtPageMaxSlot * kXadSize;   // 4096

// header.flag values (fs/jfs/jfs_btree.h / jfs_types.h).
constexpr std::uint8_t kBtRoot = 0x01;
constexpr std::uint8_t kBtLeaf = 0x02;
constexpr std::uint8_t kBtInternal = 0x04;
constexpr std::uint8_t kBtTypeMask = kBtLeaf | kBtInternal;
constexpr std::uint8_t kDxdIndex = 0x80;  // B+-tree index marker

// xad.flag values.
constexpr std::uint8_t kXadNew = 0x01;
constexpr std::uint8_t kXadExtended = 0x02;
constexpr std::uint8_t kXadCompressed = 0x04;
constexpr std::uint8_t kXadNotRecorded = 0x08;
constexpr std::uint8_t kXadCow = 0x10;

// Field widths of the packed xad_t encoding.
constexpr std::uint64_t kXad40BitMask = (1ULL << 40) - 1;
constexpr std::uint64_t kXad24BitMask = (1ULL << 24) - 1;
constexpr std::uint64_t kMaxLogicalBlocks = 1ULL << 40;
constexpr std::uint64_t kMaxPhysicalBlocks = 1ULL << 40;

// Decoded extent allocation descriptor.  All block numbers are in units of
// the aggregate block size (s_bsize).
struct Xad {
    std::uint8_t flag = 0;
    std::uint64_t logical_offset = 0;  // 40-bit: (off1 << 32) | off2
    std::uint64_t length = 0;           // 24-bit
    std::uint64_t phys_addr = 0;       // 40-bit: (addr1 << 32) | addr2

    // Returns true and sets end = logical_offset + length unless the
    // addition wraps a uint64.
    bool logical_end(std::uint64_t& end) const;
    bool phys_end(std::uint64_t& end) const;
};

// Decodes a 16-byte on-disk xad_t.  The caller must guarantee 16 readable
// bytes at disk (the verifier always bounds-checks first).
//
// Wire layout (little-endian, Linux JFS):
//   +0  u8   flag
//   +1  u8[2] reserved
//   +3  u8   off1        (top 8 bits of the 40-bit logical offset)
//   +4  le32 off2        (low 32 bits of the logical offset)
//   +8  le32 len_addr    (low 24 bits = length; high 8 bits = addr1,
//                          the top 8 bits of the 40-bit physical address)
//   +12 le32 addr2       (low 32 bits of the physical address)
Xad decode_xad(const std::uint8_t* bytes);

// Encodes an Xad back into the 16-byte wire representation (used by the
// test image builder).  Values are masked to their field widths.
void encode_xad(std::uint8_t* bytes, const Xad& xad);

// Decodes the 8-byte pxd_t { le32 len_addr; le32 addr2; } carried in the
// xt header's self field (and as xad loc).
struct Pxd {
    std::uint64_t address = 0;
    std::uint32_t length = 0;
};
Pxd decode_pxd(const std::uint8_t* bytes);
void encode_pxd(std::uint8_t* bytes, std::uint64_t address,
                std::uint32_t length);

// Returns a short human-readable rendering of an xad for diagnostics.
std::string describe_xad(const Xad& xad);

}  // namespace jfsverify

#endif  // JFSVERIFY_XAD_HPP
