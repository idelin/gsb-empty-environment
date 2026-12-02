#ifndef SQUASHFS_INSPECTOR_HPP
#define SQUASHFS_INSPECTOR_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace squashfs {

enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3
};

enum class FindingCode : std::uint16_t {
    None = 0,

    TruncatedImage,
    InvalidMagic,
    UnsupportedVersion,
    InvalidBlockSize,
    BlockLogMismatch,
    BytesUsedOutOfRange,
    InvalidTableOffset,
    TablesNotOrdered,
    TableOverlap,
    InvalidRootInode,

    InvalidMetadataBlock,
    MetadataOutOfRange,
    MetadataBlockEmpty,
    MetadataTooLarge,
    UnsupportedCompression,
    DecompressionFailed,
    MetadataExpansionLimit,
    MetadataBlockLimit,

    InvalidInode,
    InodeLimitExceeded,
    InodeNumberMismatch,
    InodeTypeMismatch,
    ResourceLimitExceeded,

    DirectoryMalformed,
    InvalidDirectoryEntry,
    UnsafeName,
    DuplicateDirectoryEntry,
    PathTraversal,
    DirectoryLoop,
    DirectoryDepthExceeded,

    SymlinkEscape,
    UnsafeSymlinkTarget,
    DeviceNode,
    PrivilegedMode,

    FileBlockOutOfRange,
    InvalidDataBlockSize,
    DataBlockOverlap,
    SharedDataBlock,
    BlockSharingBomb,
    FragmentOutOfRange,
    FragmentOffsetOutOfRange,
    ExpansionRatioExceeded,

    IoError
};

const char* toString(Severity severity) noexcept;
const char* toString(FindingCode code) noexcept;

struct SquashFsFinding {
    FindingCode code = FindingCode::None;
    Severity severity = Severity::Info;
    std::uint64_t offset = 0;
    std::string path;
    std::string message;
};

struct InspectionPolicy {
    // The ratio is total logical regular-file bytes divided by the physical
    // image size. A value of 0 disables the expansion-ratio check.
    double max_expansion_ratio = 100.0;

    // Each compressed metadata block is at most 8192 logical bytes. This is a
    // smaller, independent budget for the attacker-controlled metadata path.
    double max_metadata_expansion_ratio = 128.0;

    std::uint32_t max_directory_depth = 64;
    std::uint32_t max_inodes = 1000000;
    std::uint32_t max_directory_entries = 1000000;
    std::uint32_t max_blocks_per_file = 4194304;
    std::uint32_t max_metadata_blocks = 100000;
    std::uint32_t max_symlink_target_size = 4096;
    std::uint32_t max_path_length = 4096;

    bool warn_device_nodes = true;
    bool warn_suid_sgid = true;
    bool treat_warnings_as_errors = false;

    // When enabled, compressed file data blocks are also passed to the
    // decompression callback and checked against the logical block size.
    bool verify_compressed_data = false;
};

struct InspectionSummary {
    bool superblock_valid = false;
    bool tree_valid = false;
    bool ok = false;
    bool admitted = false;

    std::size_t image_size = 0;
    std::uint64_t bytes_used = 0;
    std::uint64_t inode_count = 0;
    std::uint64_t directories = 0;
    std::uint64_t regular_files = 0;
    std::uint64_t symlinks = 0;
    std::uint64_t device_nodes = 0;
    std::uint64_t total_logical_bytes = 0;
    std::uint64_t total_physical_file_bytes = 0;
    std::uint64_t metadata_logical_bytes = 0;
    std::uint64_t metadata_physical_bytes = 0;
    std::uint64_t metadata_blocks = 0;
    double expansion_ratio = 0.0;

    std::vector<SquashFsFinding> findings;

    bool hasFinding(FindingCode code) const noexcept;
    std::size_t countFindings(FindingCode code) const noexcept;
    std::size_t countSeverity(Severity severity) const noexcept;
    bool hasErrors() const noexcept;
};

// The callback receives (compression id, compressed bytes, maximum output
// bytes, output buffer). It returns false on malformed input. The library
// never invokes it for metadata blocks carrying the 0x8000 uncompressed flag.
using DecompressionCallback = std::function<bool(
    std::uint16_t compression,
    const std::uint8_t* input,
    std::size_t input_size,
    std::size_t max_output_size,
    std::vector<std::uint8_t>& output)>;

class SquashFsInspector {
public:
    SquashFsInspector();
    explicit SquashFsInspector(InspectionPolicy policy);

    void setPolicy(const InspectionPolicy& policy);
    const InspectionPolicy& policy() const noexcept;

    void setDecompressionCallback(DecompressionCallback callback);
    void clearDecompressionCallback();

    InspectionSummary inspect(const std::uint8_t* data, std::size_t size) const;
    InspectionSummary inspect(const std::vector<std::uint8_t>& image) const;
    InspectionSummary inspectFile(const std::string& path) const;

private:
    InspectionPolicy policy_;
    DecompressionCallback decompressor_;
};

} // namespace squashfs

// Convenience aliases for embedding hosts that expose a single inspection
// namespace to their own callers.
using SquashFsInspector = squashfs::SquashFsInspector;
using InspectionPolicy = squashfs::InspectionPolicy;
using SquashFsFinding = squashfs::SquashFsFinding;
using InspectionSummary = squashfs::InspectionSummary;

#endif
