#ifndef JFSVERIFY_SUPERBLOCK_HPP
#define JFSVERIFY_SUPERBLOCK_HPP

#include <cstdint>
#include <string>

#include "jfsverify/byte_image.hpp"
#include "jfsverify/diagnostics.hpp"

namespace jfsverify {

// Fixed on-disk locations (Linux JFS aggregate layout, jfs_filsys.h):
//   primary superblock  : 64 * 512 = 32768 (32 KiB reserved area)
//   secondary superblock: 120 * 512 = 61440 (SUPER2_B)
constexpr std::size_t kPrimarySuperblockOffset = 32768U;
constexpr std::size_t kBackupSuperblockOffset = 120U * 512U;

constexpr char kJfsMagic[4] = {'J', 'F', 'S', '1'};
constexpr std::uint32_t kJfsVersion = 2;

// Offsets of the fields required by the forensic specification
// (struct jfs_superblock, fs/jfs/jfs_superblock.h).
constexpr std::size_t kSbOffMagic = 0x00;   // char[4] "JFS1"
constexpr std::size_t kSbOffVersion = 0x04; // __le32
constexpr std::size_t kSbOffSize = 0x08;    // __le64 aggregate blocks
constexpr std::size_t kSbOffBsize = 0x10;   // __le32 aggregate block size
constexpr std::size_t kSbOffL2Bsize = 0x14; // __le16 log2(s_bsize)
constexpr std::size_t kSbOffL2Bfactor = 0x16;
constexpr std::size_t kSbOffPbsize = 0x18;  // __le32 physical sector size
constexpr std::size_t kSbOffL2Pbsize = 0x1c;
constexpr std::size_t kSbOffAgsize = 0x20;  // __le32 allocation group size
constexpr std::size_t kSbRequiredSize = 0x24;

struct SuperblockInfo {
    std::size_t offset = 0;
    std::uint8_t magic[4] = {0, 0, 0, 0};
    std::uint32_t version = 0;
    std::uint64_t size_blocks = 0;   // s_size
    std::uint32_t block_size = 0;    // s_bsize
    std::uint16_t l2_block_size = 0; // s_l2bsize
    std::uint16_t l2_block_factor = 0;
    std::uint32_t physical_block_size = 0;
    std::uint16_t l2_physical_block_size = 0;
    std::uint32_t ag_size = 0;       // s_agsize (blocks)
    bool magic_valid = false;
};

struct SuperblockLayout {
    std::size_t primary_offset = kPrimarySuperblockOffset;
    std::size_t backup_offset = kBackupSuperblockOffset;
    bool require_backup = true;
};

// Parses and validates one superblock copy.  Emits diagnostics into report.
// Returns true only when the magic and the core geometry fields are valid.
bool parse_superblock(const ImageView& image, std::size_t offset,
                      const char* label, SuperblockInfo& info, Report& report);

// Parses the primary and (optionally) backup superblock and compares the
// geometry fields required by the task: s_bsize, s_l2bsize, s_size,
// s_agsize (plus magic/version).  Returns the effective block size to use
// for block-address translation (falls back to fallback_block_size).
std::uint32_t verify_superblocks(const ImageView& image,
                                 const SuperblockLayout& layout,
                                 std::uint32_t fallback_block_size,
                                 SuperblockInfo& primary, Report& report);

// Human-readable one-line summary of a parsed superblock.
std::string describe_superblock(const SuperblockInfo& info);

}  // namespace jfsverify

#endif  // JFSVERIFY_SUPERBLOCK_HPP
