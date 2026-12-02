// Internal on-disk layout constants and endian-safe accessors for UFS2.
//
// Offset sources (cross-checked against FreeBSD sys/ufs/ffs/fs.h, the
// clean-room ufs-core reader and the NanaZip/7-Zip UFS handler offsets):
//   * superblock candidates SBLOCK_UFS2 = 65536 and SBLOCK_PIGGY = 262144;
//   * fs_magic (0x19540119) at offset 1372 (0x55C) inside struct fs;
//   * fs_ckhash (CRC-32C) at offset 1304 (0x518);
//   * classic geometry prefix: fs_ncg@44, fs_bsize@48, fs_fsize@52,
//     fs_ipg@136, fs_fpg@140, fs_size (fragment count) @36;
//   * struct cg: cg_magic@4 (CG_MAGIC 0x090255), cg_cgx@12,
//     cg_old_ncyl@16 (i16), cg_btotoff@84, cg_boff@88 (fragment free map),
//     cg_iusedoff@92 (inode used map); offsets are byte offsets from the
//     cylinder-group header start;
//   * ufs2_dinode is 256 bytes: di_mode@0 (u16), di_size@16 (u64),
//     di_db[12] (i64) @112, di_ib[3] (i64) @208.

#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace ufs2audit::codec {

constexpr std::uint32_t kUfs2Magic = 0x19540119u;
constexpr std::uint32_t kCgMagic = 0x00090255u;

constexpr std::uint64_t kSbOffsetUfs2 = 65536;   // 0x10000 SBLOCK_UFS2
constexpr std::uint64_t kSbOffsetPiggy = 262144; // 0x40000 SBLOCK_PIGGY
constexpr std::uint32_t kSblockSize = 8192;      // SBLOCKSIZE

constexpr std::uint32_t kDinodeSize = 256;
constexpr std::uint32_t kNdAddr = 12;
constexpr std::uint32_t kNiAddr = 3;
constexpr std::uint32_t kMaxFrag = 8;

// struct fs offsets (bytes relative to superblock start).
constexpr std::size_t kFsOffSblkno = 8;
constexpr std::size_t kFsOffCblkno = 12;
constexpr std::size_t kFsOffIblkno = 16;
constexpr std::size_t kFsOffDblkno = 20;
constexpr std::size_t kFsOffSize = 36;
constexpr std::size_t kFsOffNcg = 44;
constexpr std::size_t kFsOffBsize = 48;
constexpr std::size_t kFsOffFsize = 52;
constexpr std::size_t kFsOffFrag = 56;
constexpr std::size_t kFsOffFpb = 96;
constexpr std::size_t kFsOffBshift = 100;
constexpr std::size_t kFsOffFshift = 104;
constexpr std::size_t kFsOffSbsize = 108;
constexpr std::size_t kFsOffCgsize = 112;
constexpr std::size_t kFsOffIpg = 136;
constexpr std::size_t kFsOffFpg = 140;
constexpr std::size_t kFsOffCkhash = 1304; // 0x518
constexpr std::size_t kFsOffMagic = 1372;  // 0x55C

// struct cg offsets (bytes relative to cylinder-group start).
constexpr std::size_t kCgOffMagic = 4;
constexpr std::size_t kCgOffCgx = 12;
constexpr std::size_t kCgOffOldNcyl = 16;
constexpr std::size_t kCgOffOldNiblk = 18;
constexpr std::size_t kCgOffNdblk = 20;
constexpr std::size_t kCgOffBtotOff = 84;
constexpr std::size_t kCgOffBoff = 88;
constexpr std::size_t kCgOffIusedOff = 92;
constexpr std::size_t kCgFixedHeaderBytes = 132;

// ufs2_dinode offsets.
constexpr std::size_t kInodeOffMode = 0;
constexpr std::size_t kInodeOffNlink = 2;
constexpr std::size_t kInodeOffSize = 16;
constexpr std::size_t kInodeOffGen = 96;
constexpr std::size_t kInodeOffDb = 112;
constexpr std::size_t kInodeOffIb = 208;

constexpr std::uint16_t kIfmtMask = 0xF000u;
constexpr std::uint16_t kIfReg = 0x8000u;

enum class ByteOrder { Little, Big };

inline std::uint16_t readU16(const std::uint8_t* p, ByteOrder order) {
    std::uint16_t value = 0;
    if (order == ByteOrder::Little) {
        value = static_cast<std::uint16_t>(p[0]) |
                static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
    } else {
        value = static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) << 8) |
                static_cast<std::uint16_t>(p[1]);
    }
    return value;
}

inline std::uint32_t readU32(const std::uint8_t* p, ByteOrder order) {
    std::uint32_t value = 0;
    if (order == ByteOrder::Little) {
        value = static_cast<std::uint32_t>(p[0]) |
                (static_cast<std::uint32_t>(p[1]) << 8) |
                (static_cast<std::uint32_t>(p[2]) << 16) |
                (static_cast<std::uint32_t>(p[3]) << 24);
    } else {
        value = (static_cast<std::uint32_t>(p[0]) << 24) |
                (static_cast<std::uint32_t>(p[1]) << 16) |
                (static_cast<std::uint32_t>(p[2]) << 8) |
                static_cast<std::uint32_t>(p[3]);
    }
    return value;
}

inline std::int32_t readI32(const std::uint8_t* p, ByteOrder order) {
    return static_cast<std::int32_t>(readU32(p, order));
}

inline std::int64_t readI64(const std::uint8_t* p, ByteOrder order) {
    std::uint64_t value = 0;
    if (order == ByteOrder::Little) {
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
        }
    } else {
        for (int i = 0; i < 8; ++i) {
            value = (value << 8) | static_cast<std::uint64_t>(p[i]);
        }
    }
    return static_cast<std::int64_t>(value);
}

inline void writeU16(std::uint8_t* p, std::uint16_t value, ByteOrder order) {
    if (order == ByteOrder::Little) {
        p[0] = static_cast<std::uint8_t>(value & 0xFFu);
        p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    } else {
        p[0] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
        p[1] = static_cast<std::uint8_t>(value & 0xFFu);
    }
}

inline void writeU32(std::uint8_t* p, std::uint32_t value, ByteOrder order) {
    if (order == ByteOrder::Little) {
        for (int i = 0; i < 4; ++i) {
            p[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
        }
    } else {
        for (int i = 0; i < 4; ++i) {
            p[i] = static_cast<std::uint8_t>((value >> (24 - 8 * i)) & 0xFFu);
        }
    }
}

inline void writeI64(std::uint8_t* p, std::int64_t value, ByteOrder order) {
    const std::uint64_t bits = static_cast<std::uint64_t>(value);
    if (order == ByteOrder::Little) {
        for (int i = 0; i < 8; ++i) {
            p[i] = static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFFu);
        }
    } else {
        for (int i = 0; i < 8; ++i) {
            p[i] = static_cast<std::uint8_t>((bits >> (56 - 8 * i)) & 0xFFu);
        }
    }
}

inline bool isPowerOfTwo(std::uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

// Bounds-checked view over the image bytes used by the auditor.
class ByteView {
public:
    ByteView() = default;
    ByteView(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    const std::uint8_t* at(std::uint64_t offset, std::size_t length) const {
        if (data_ == nullptr || length > size_) {
            return nullptr;
        }
        if (offset > static_cast<std::uint64_t>(size_ - length)) {
            return nullptr;
        }
        return data_ + static_cast<std::size_t>(offset);
    }

    std::size_t size() const { return size_; }
    const std::uint8_t* data() const { return data_; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

// Detect the byte order used to store the UFS2 magic at `magicOffset` inside
// a superblock window. Returns false when neither interpretation matches.
inline bool detectMagicOrder(const std::uint8_t* sb, std::size_t sbLen,
                             std::size_t magicOffset, ByteOrder& order) {
    if (magicOffset + 4 > sbLen) {
        return false;
    }
    const std::uint8_t* p = sb + magicOffset;
    if (readU32(p, ByteOrder::Little) == kUfs2Magic) {
        order = ByteOrder::Little;
        return true;
    }
    if (readU32(p, ByteOrder::Big) == kUfs2Magic) {
        order = ByteOrder::Big;
        return true;
    }
    return false;
}

} // namespace ufs2audit::codec
