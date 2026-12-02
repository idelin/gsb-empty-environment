#ifndef QNX6_AUDIT_HPP
#define QNX6_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace qnx6 {

inline constexpr std::uint32_t kSuperblockMagic = 0x68191122u;
inline constexpr std::uint32_t kPrimarySuperblockOffset = 0x2000u;
inline constexpr std::uint32_t kSuperblockSize = 512u;
inline constexpr std::uint32_t kFirstDataOffset = 0x3000u;
inline constexpr std::uint32_t kSuperblockReserve = 0x1000u;
inline constexpr std::uint32_t kInodeSize = 128u;
inline constexpr std::uint32_t kDirectoryEntrySize = 32u;
inline constexpr std::uint32_t kShortNameMax = 27u;
inline constexpr std::uint32_t kLongNameMax = 510u;
inline constexpr std::uint32_t kHole = 0xFFFFFFFFu;
inline constexpr std::uint8_t kMaxTreeLevels = 6u;

inline constexpr std::uint8_t kInodeDirectory = 0x01u;
inline constexpr std::uint8_t kInodeDeleted = 0x02u;
inline constexpr std::uint8_t kInodeNormal = 0x03u;

enum class Severity {
    warning,
    error
};

enum class FindingCode {
    image_too_small,
    io_error,
    superblock_bad_magic,
    superblock_bad_checksum,
    superblock_bad_blocksize,
    superblock_bad_inode_count,
    superblock_bad_block_count,
    superblock_bad_root_levels,
    superblock_layout_mismatch,
    superblock_serial_tie,
    no_valid_superblock,
    tree_levels_out_of_range,
    tree_block_out_of_range,
    tree_block_reserved,
    tree_cycle,
    tree_block_reused,
    tree_budget_exceeded,
    tree_hole_in_used_range,
    inode_tree_truncated,
    inode_read_error,
    inode_levels_out_of_range,
    file_block_out_of_range,
    file_block_reserved,
    file_block_reused,
    file_block_unallocated,
    block_cross_owner,
    bitmap_tree_invalid,
    bitmap_too_small,
    invalid_directory_entry,
    invalid_directory_inode,
    long_filename_slot_out_of_range,
    long_filename_invalid,
    directory_cycle,
    directory_multiple_parents
};

const char* to_string(FindingCode code);

struct Finding {
    FindingCode code = FindingCode::io_error;
    Severity severity = Severity::error;
    std::uint64_t image_offset = 0;
    std::uint32_t block = kHole;
    std::uint32_t inode = 0;
    std::string detail;
};

struct RootNode {
    std::uint64_t size = 0;
    std::uint32_t ptr[16] = {};
    std::uint8_t levels = 0;
    std::uint8_t mode = 0;
};

struct SuperblockInfo {
    std::uint64_t image_offset = 0;
    std::uint32_t stored_checksum = 0;
    std::uint32_t computed_checksum = 0;
    std::uint64_t serial = 0;
    std::uint32_t blocksize = 0;
    std::uint32_t num_inodes = 0;
    std::uint32_t num_blocks = 0;
    RootNode inodes;
    RootNode bitmap;
    RootNode longfile;
    bool magic_valid = false;
    bool checksum_valid = false;
    bool fields_valid = false;
    bool valid = false;
};

struct AuditOptions {
    bool check_bitmap = true;
    bool check_directories = true;
    bool check_long_filenames = true;
    std::uint64_t max_tree_blocks = 16'000'000u;
    std::uint64_t max_inode_entries = 4'000'000u;
    std::uint64_t max_directory_entries = 16'000'000u;
};

struct AuditReport {
    std::optional<SuperblockInfo> selected;
    SuperblockInfo superblocks[2];
    std::vector<Finding> findings;
    std::uint64_t active_inodes = 0;
    std::uint64_t metadata_blocks = 0;
    std::uint64_t data_blocks = 0;

    bool ok() const;
};

std::uint32_t crc32_be(const std::uint8_t* data, std::size_t size);

AuditReport audit_image(const std::uint8_t* data, std::size_t size,
                        const AuditOptions& options = {});
AuditReport audit_image(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options = {});
AuditReport audit_file(const std::string& path,
                       const AuditOptions& options = {});

}  // namespace qnx6

#endif
