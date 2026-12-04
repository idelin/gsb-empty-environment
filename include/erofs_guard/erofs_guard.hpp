#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace erofs_guard {

inline constexpr std::uint32_t kErofsMagic = 0xE0F5E1E2U;
inline constexpr std::size_t kSuperblockOffset = 1024U;
inline constexpr std::size_t kSuperblockSize = 128U;
inline constexpr std::uint32_t kFeatureCompatSuperChecksum = 0x00000001U;

inline constexpr std::uint8_t kMinBlockBits = 9U;
inline constexpr std::uint8_t kMaxBlockBits = 16U;

inline constexpr std::uint32_t kErofsFileTypeUnknown = 0;
inline constexpr std::uint32_t kErofsFileTypeRegular = 1;
inline constexpr std::uint32_t kErofsFileTypeDirectory = 2;
inline constexpr std::uint32_t kErofsFileTypeCharDevice = 3;
inline constexpr std::uint32_t kErofsFileTypeBlockDevice = 4;
inline constexpr std::uint32_t kErofsFileTypeFifo = 5;
inline constexpr std::uint32_t kErofsFileTypeSocket = 6;
inline constexpr std::uint32_t kErofsFileTypeSymlink = 7;

enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

enum class FindingCode : std::uint16_t {
    InputReadError = 1,
    ImageTooShort = 2,
    SuperblockTruncated = 3,
    BadMagic = 4,
    InvalidBlockBits = 5,
    BlockCountOverflow = 6,
    FilesystemSizeExceedsImage = 7,
    MetaBlockOutOfRange = 8,
    XattrBlockOutOfRange = 9,
    SuperblockCrcMismatch = 10,
    UnsupportedFeatureCompat = 11,
    InodeSlotOutOfRange = 12,
    InvalidInodeFormat = 13,
    InodeSizeOutOfRange = 14,
    XattrRegionOutOfRange = 15,
    DataBlockOutOfRange = 16,
    ChunkIndexOutOfRange = 17,
    DirectoryBlockOutOfRange = 18,
    DirentHeaderTruncated = 19,
    DirentCountAlignment = 20,
    NameOffsetOverlap = 21,
    NameOffsetNotMonotonic = 22,
    NameOffsetOutOfRange = 23,
    EmptyFileName = 24,
    FileNameTooLong = 25,
    IllegalFileNameByte = 26,
    PathTraversalName = 27,
    InvalidFileType = 28,
    DirectoryCycle = 29,
    DirectoryHardLink = 30,
    DirectoryDepthExceeded = 31,
    CompressionHeaderOutOfRange = 32,
    CompressionIndexTruncated = 33,
    InvalidCompressionAlgorithm = 34,
    CompressedBlockOutOfRange = 35,
    CompressionIndexInvalid = 36,
    CompressionRatioTooHigh = 37,
};

enum class InodeLayout : std::uint8_t {
    FlatPlain = 0,
    CompressedFull = 1,
    FlatInline = 2,
    CompressedCompact = 3,
    ChunkBased = 4,
    Invalid = 255,
};

struct Finding {
    FindingCode code = FindingCode::InputReadError;
    Severity severity = Severity::Error;
    std::string code_name;
    std::string message;
    std::uint64_t offset = 0;
    std::uint64_t detail = 0;
};

struct ScanOptions {
    std::uint64_t max_directory_depth = 128;
    std::uint64_t max_compression_ratio = 256;
    std::uint32_t max_file_name_bytes = 255;
    bool verify_superblock_checksum = true;
    bool reject_unknown_compression_algorithms = true;
};

struct ScanStats {
    std::uint64_t image_bytes = 0;
    std::uint32_t block_size_bits = 0;
    std::uint64_t block_size = 0;
    std::uint32_t block_count = 0;
    std::uint32_t root_nid = 0;
    std::uint64_t filesystem_bytes = 0;
    std::size_t inodes_audited = 0;
    std::size_t directories_visited = 0;
    std::size_t directory_entries_parsed = 0;
    std::size_t compressed_inodes_audited = 0;
};

struct ScanReport {
    std::vector<Finding> findings;
    ScanStats stats;
    bool readable = true;

    bool safe() const;
    bool has(FindingCode code) const;
    std::size_t count(FindingCode code) const;
    const Finding* first(FindingCode code) const;
    std::string format_text() const;
    std::string format_json() const;
};

const char* finding_code_name(FindingCode code);
const char* severity_name(Severity severity);
const char* inode_layout_name(InodeLayout layout);

std::uint32_t crc32c_castagnoli(const std::uint8_t* data, std::size_t length);
std::uint32_t crc32c_castagnoli_update(std::uint32_t crc,
                                      const std::uint8_t* data,
                                      std::size_t length);

ScanReport scan_bytes(const std::vector<std::uint8_t>& image,
                      const ScanOptions& options = {});

ScanReport scan_file(const std::string& path, const ScanOptions& options = {});

}  // namespace erofs_guard
