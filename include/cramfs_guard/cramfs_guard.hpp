// SPDX-License-Identifier: MIT
//
// cramfs_guard - static safety validator for read-only Linux CramFS images.
//
// The library parses the classic little-endian CramFS on-disk layout
// (superblock header + embedded root inode, 12-byte bit-packed inodes,
// shift-encoded 4-byte-unit offsets, end-offset block pointer tables)
// and performs bounds, overlap, cycle and containment checks without
// ever decompressing or mounting the image.
//
// C++17 standard library only; no third-party dependencies.

#ifndef CRAMFS_GUARD_CRAMFS_GUARD_HPP
#define CRAMFS_GUARD_CRAMFS_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cramfs_guard {

// ---------------------------------------------------------------------------
// On-disk format constants (Linux CramFS, classic little-endian format)
// ---------------------------------------------------------------------------

/// First u32 of every standard CramFS image (stored little-endian).
constexpr std::uint32_t kCramFsMagic = 0x28CD3D45u;

/// 16-byte signature field at superblock offset 16 (exactly 16 chars, no NUL).
constexpr const char* kCramFsSignature = "Compressed ROMFS";
constexpr std::size_t kCramFsSignatureLength = 16;

/// Size of the superblock header (magic .. version), in bytes.
constexpr std::size_t kSuperHeaderSize = 40;

/// The classic superblock embeds the root inode immediately after the header.
constexpr std::size_t kRootInodeOffset = 40;

/// Size of one on-disk `struct cramfs_inode`: three packed u32 bitfield words.
constexpr std::size_t kInodeRecordSize = 12;

/// Header (40) + embedded root inode (12) = 52-byte superblock record.
constexpr std::size_t kSuperRecordSize = kSuperHeaderSize + kInodeRecordSize;

/// Offset of the fsidcrc u32 inside the superblock record.
constexpr std::size_t kFsidCrcOffset = 32;

// Word 0 of an inode: mode in low 16 bits, uid in high 16 bits.
// Word 1: size in low 24 bits, gid in high 8 bits.
constexpr std::uint32_t kInodeSizeMask = 0x00FFFFFFu;
constexpr unsigned kInodeGidShift = 24;

// Word 2: namelen (6 bits, name length in 4-byte words) in low bits and
// offset (26 bits, byte offset divided by 4) in the remaining high bits.
constexpr std::uint32_t kInodeNamelenMask = 0x3Fu;
constexpr unsigned kInodeOffsetFieldShift = 6;
constexpr std::uint32_t kInodeOffsetFieldMask = (1u << 26) - 1;

/// Offsets are stored right-shifted by 2 (in units of 4 bytes); expansion
/// to a byte address is a left shift by 2.
constexpr unsigned kOffsetUnitShift = 2;

/// `namelen` stores the padded name record size divided by 4.
constexpr unsigned kNameWordShift = 2;

/// CramFS compresses one page (4096 bytes) per block.
constexpr std::uint64_t kDefaultBlockSize = 4096;

/// Block pointer entries carry flag bits in their low two bits; the masked
/// value is the 4-byte aligned end offset of the block.
constexpr std::uint32_t kBlockPointerMask = 0xFFFFFFFCu;
constexpr std::uint32_t kBlockFlagUncompressed = 0x00000001u;
constexpr std::uint32_t kBlockFlagCompressed = 0x00000002u;

/// POSIX file-type bits (high nibble of `mode`).
constexpr std::uint16_t kModeTypeMask = 0xF000u;
constexpr std::uint16_t kTypeDirectory = 0x4000u;
constexpr std::uint16_t kTypeRegular = 0x8000u;
constexpr std::uint16_t kTypeSymlink = 0xA000u;
constexpr std::uint16_t kTypeBlockDevice = 0x6000u;
constexpr std::uint16_t kTypeCharDevice = 0x2000u;
constexpr std::uint16_t kTypeFifo = 0x1000u;
constexpr std::uint16_t kTypeSocket = 0xC000u;

/// Expand a shift-encoded CramFS offset (byte offset >> 2) to bytes.
constexpr std::uint64_t expandShiftedOffset(std::uint32_t encoded_units) {
    return static_cast<std::uint64_t>(encoded_units) << kOffsetUnitShift;
}

// ---------------------------------------------------------------------------
// Findings
// ---------------------------------------------------------------------------

enum class IssueCode {
    None = 0,
    ImageTooShort,              // Buffer does not even contain the superblock.
    BadMagic,                   // Superblock magic != 0x28CD3D45.
    BadSignature,               // "Compressed ROMFS" signature mismatch.
    DeclaredSizeMismatch,       // Superblock size differs from actual length.
    CrcMismatch,                // fsidcrc verification failed.
    RootInodeInvalid,           // Embedded root inode missing or not a directory.
    OffsetOutOfBounds,          // Shift-expanded offset / region escapes image.
    InodeTruncated,             // An inode record cannot be fully read.
    NameTruncated,              // Padded name record escapes its stream/image.
    EmptyName,                  // A child entry carries a zero namelen field.
    ChildIntervalOverlap,       // Node (inode+name) intervals overlap/alias.
    DirectoryCycle,             // Parent/child/sibling offset ring or reuse.
    RecursionDepthExceeded,     // Configured traversal depth limit hit.
    BlockTableOutOfBounds,      // Block pointer table array escapes the image.
    BlockPointerOutOfRange,     // A block pointer lies outside the image.
    BlockPointerNotMonotonic,   // Block pointer table is not strictly increasing.
    BlockSpanInvalid,           // Computed block span is empty/negative.
    DataBlockOverlap,           // Two data block intervals overlap.
    HighCompressionRatio,       // Block expansion ratio exceeds threshold.
    SymlinkTargetTruncated,     // Symlink target bytes escape the image.
    SymlinkTargetInvalid,       // Empty or otherwise malformed symlink target.
    SymlinkEscape,              // Target resolves outside the image root.
    UnsupportedInodeType,       // Mode type is not a known CramFS/POSIX type.
    ZeroSizeOffsetMismatch,     // Zero-size node carries a non-zero offset.
    IoError                     // Image file could not be read.
};

enum class Severity {
    Info,
    Warning,
    Error
};

/// Stable machine-readable name of an issue code (used in text/JSON output).
const char* issueCodeName(IssueCode code);

/// Human-readable severity label.
const char* severityName(Severity severity);

struct Issue {
    IssueCode code = IssueCode::None;
    Severity severity = Severity::Error;
    /// Logical path inside the image ("/" for the root/superblock).
    std::string path;
    /// Primary related byte offset in the image (0 when not applicable).
    std::uint64_t offset = 0;
    /// Diagnostic message (English, stable wording).
    std::string message;
};

struct Stats {
    std::uint64_t imageBytes = 0;
    std::uint64_t declaredSize = 0;
    std::uint64_t inodeRecordsVisited = 0;
    std::uint64_t directories = 0;
    std::uint64_t regularFiles = 0;
    std::uint64_t symlinks = 0;
    std::uint64_t specialFiles = 0;
    std::uint64_t blockPointers = 0;
    std::uint64_t dataBlocks = 0;
    std::uint64_t highRatioBlocks = 0;
    /// Largest uncompressed/stored ratio observed (permille-free double).
    double maxCompressionRatio = 0.0;
    std::uint64_t maxDepthReached = 0;
};

struct Config {
    /// Maximum directory nesting depth before traversal is aborted.
    std::uint64_t maxRecursionDepth = 256;

    /// A block whose uncompressed size / stored span is at least this value
    /// is counted as a high expansion-ratio block (decompression-bomb risk).
    double highCompressionRatioThreshold = 64.0;

    /// Verify the superblock fsidcrc (IEEE CRC-32).
    bool verifyCrc = true;

    /// Cross-check superblock `size` against the actual image length.
    bool checkDeclaredSize = true;

    /// Convenience for callers that treat warnings as admission failures.
    bool treatWarningsAsErrors = false;
};

struct Report {
    /// True once the structural traversal ran to its natural end.
    bool completed = false;
    /// True when the superblock CRC matched (either supported coverage).
    bool crcOk = false;
    std::vector<Issue> issues;
    Stats stats;

    bool has(IssueCode code) const;
    const Issue* find(IssueCode code) const;
    int countBySeverity(Severity severity) const;
    int errorCount() const;
    int warningCount() const;
    int infoCount() const;

    /// No Error-level findings. Warnings are advisory unless
    /// `warningsAsErrors` is set.
    bool acceptable(bool warningsAsErrors = false) const;

    /// Human-readable multi-line report.
    std::string toText() const;

    /// Machine-readable JSON report.
    std::string toJson() const;
};

/// Validate an in-memory image. The pointer must remain valid for the call.
Report validateImage(const std::uint8_t* data, std::size_t size,
                     const Config& config = Config{});

/// Validate an image held in a byte vector.
Report validateImage(const std::vector<std::uint8_t>& image,
                     const Config& config = Config{});

/// Read and validate an image file from disk. On I/O failure the returned
/// report contains a single `IoError` issue.
Report validateFile(const std::string& path, const Config& config = Config{});

}  // namespace cramfs_guard

#endif  // CRAMFS_GUARD_CRAMFS_GUARD_HPP
