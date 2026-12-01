// SPDX-License-Identifier: MIT
//
// Zero-dependency C++17 JBD2 (Journaling Block Device v2) raw-log admission
// verifier.
//
// The library consumes the raw bytes of a big-endian JBD2 journal image (the
// journal device / journal inode contents, with the 1024-byte journal
// superblock at byte offset 0) and performs:
//
//   1. Strict journal_superblock_s parsing and CRC-32C superblock checksum
//      verification (JBD2_FEATURE_INCOMPAT_CSUM_V3 + 64BIT profile).
//   2. Ring-buffer scan from s_start over complete committed transactions
//      (DESCRIPTOR -> data blocks -> optional REVOKE -> COMMIT), including
//      header magic/sequence checks, journal_block_tag3_t validation and
//      UUID-seeded CRC-32C tag/commit checksums, SAME_UUID / ESCAPE /
//      LAST_TAG handling and strict revoke r_count bounds.
//   3. Replay-target safety audit: filesystem block boundary, read-only
//      protected ranges (boot sector / superblock copies) and the journal's
//      own physical extent (self-modification loop), plus revocation filtering
//      by later higher-sequence revoke blocks.
//
// The library never performs I/O, allocation of attacker-controlled sizes and
// never throws across the API boundary (all failures are reported through
// Report::error).  It is intended to be embedded in an admission scan service
// that inspects an untrusted ext4 image before letting the kernel replay its
// dirty journal.
#ifndef JBD2_JBD2_HPP
#define JBD2_JBD2_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace jbd2 {

// On-disk constants (include/linux/jbd2.h).
constexpr uint32_t kJbd2MagicNumber = 0xC03B3998u;

constexpr uint32_t kBlockDescriptor = 1u; // JBD2_DESCRIPTOR_BLOCK
constexpr uint32_t kBlockCommit = 2u;      // JBD2_COMMIT_BLOCK
constexpr uint32_t kBlockSuperblockV1 = 3u;
constexpr uint32_t kBlockSuperblockV2 = 4u;
constexpr uint32_t kBlockRevoke = 5u;     // JBD2_REVOKE_BLOCK

// s_feature_incompat bits.
constexpr uint32_t kFeatureIncompatRevoke = 0x00000001u;
constexpr uint32_t kFeatureIncompat64Bit = 0x00000002u;
constexpr uint32_t kFeatureIncompatAsyncCommit = 0x00000004u;
constexpr uint32_t kFeatureIncompatCsumV2 = 0x00000008u;
constexpr uint32_t kFeatureIncompatCsumV3 = 0x00000010u;
constexpr uint32_t kFeatureIncompatFastCommit = 0x00000020u;

// journal_block_tag3_s t_flags.
constexpr uint32_t kTagFlagSameUuid = 0x0001u;
constexpr uint32_t kTagFlagDeleted = 0x0002u;
constexpr uint32_t kTagFlagEscape = 0x0004u;
constexpr uint32_t kTagFlagLastTag = 0x0008u;
constexpr uint32_t kKnownTagFlags =
    kTagFlagSameUuid | kTagFlagDeleted | kTagFlagEscape | kTagFlagLastTag;

// Checksum algorithm codes stored in s_checksum_type (and commit headers).
constexpr uint8_t kChecksumTypeCrc32 = 1u;
constexpr uint8_t kChecksumTypeCrc32c = 4u;

constexpr std::size_t kSuperblockSize = 1024u;
constexpr std::size_t kUuidSize = 16u;
constexpr std::size_t kJournalHeaderSize = 12u;
constexpr std::size_t kRevokeHeaderSize = 16u; // journal_header_t + __be32 r_count
constexpr std::size_t kTag3Size = 16u;        // journal_block_tag3_t
// Offset of h_chksum[0] inside a commit_header (after the 12-byte header,
// chksum_type/size and 2 padding bytes).
constexpr std::size_t kCommitBlockChecksumOffset = 0x10u;
// Offset of s_chksum[0] inside journal_superblock_s.
constexpr std::size_t kSuperblockChecksumOffset = 0x114u;

// Stable machine-readable failure codes.  `Error::Ok` means the journal image
// passed every structural, checksum and safety check.
enum class Error : int {
    Ok = 0,
    NullBuffer,
    TruncatedImage,             // image shorter than the 1024-byte superblock
    BadSuperblockMagic,
    BadSuperblockType,          // h_blocktype not 3 or 4
    BadBlockSize,               // s_blocksize not a power of two in [1024,65536]
    BadMaxLen,                  // s_maxlen is zero / implausible
    BadFirst,                   // s_first >= s_maxlen (or otherwise invalid)
    BadStart,                   // s_start outside the [s_first, s_maxlen) ring
    BadFeatures,                // illegal / mutually exclusive / unsupported bits
    BadChecksumType,            // CSUM_V3 journal without CRC32C checksum type
    SuperblockChecksum,         // superblock CRC32C mismatch
    ShortBlockRead,             // a block/tag/revoke record crosses image end
    BadHeaderMagic,              // a journal block header magic is wrong
    BadHeaderType,              // block type does not fit the transaction grammar
    BadHeaderSequence,          // sequence mismatch inside txn / non-increasing
    BadTag,                     // tag overruns descriptor block / unknown flags
    TagChecksum,                // journal_block_tag3_t t_checksum mismatch
    CommitChecksum,             // COMMIT block CRC32C mismatch
    BadRevokeCount,             // r_count < header length or > s_blocksize / stride
    BadTransactionLayout,       // missing data/commit or malformed transaction
    TargetOutOfFilesystem,      // t_blocknr >= filesystem total blocks
    TargetProtectedRange,       // target hits a caller-protected block range
    TargetJournalSelf,          // target hits the journal's own physical extent
    NoCompleteTransaction,      // no valid committed transaction found
    InvalidPolicy,              // audit policy itself is inconsistent
    InternalError,
};

// Half-open physical block range [begin_block, end_block).  Block numbers are
// filesystem/device-relative (the same address space as t_blocknr).
struct BlockRange {
    uint64_t begin_block = 0;
    uint64_t end_block = 0; // exclusive

    bool contains(uint64_t block) const noexcept {
        return block >= begin_block && block < end_block;
    }
};

// Inputs for the replay-target safety audit.  The journal superblock does not
// describe the surrounding filesystem, so the admission service supplies the
// filesystem geometry it obtained from the outer ext4 superblock / image.
struct AuditPolicy {
    // Total number of blocks in the filesystem/partition that hosts the
    // journal.  Targets with t_blocknr >= fs_total_blocks are rejected.
    // Zero disables the boundary check (a warning is emitted) and is only
    // appropriate for offline structural checks.
    uint64_t fs_total_blocks = 0;

    // Extra read-only ranges (boot sector, primary/backup ext4 superblocks,
    // group descriptor backups, ...) expressed as half-open block ranges.
    std::vector<BlockRange> protected_ranges;

    // Physical extents occupied by the journal itself in the filesystem block
    // space.  Replaying a data block onto these blocks would overwrite the
    // log being scanned (self-modification / replay loop) and is rejected.
    std::vector<BlockRange> journal_ranges;

    // When true, block 0 is always treated as protected (MBR/boot sector and
    // the start of the primary ext4 superblock region for every standard
    // fs block size).  Callers parsing the ext4 superblock should add the
    // exact superblock/GDT backup ranges via protected_ranges.
    bool protect_boot_block = true;

    // Optional outer ext4 geometry.  When fs_block_size and blocks_per_group
    // are both non-zero (and fs_total_blocks is set), the verifier
    // automatically protects the boot/primary superblock and every sparse
    // superblock backup location (groups 1 and powers of 3/5/7) in addition
    // to the explicit protected_ranges.
    uint32_t fs_block_size = 0;
    uint32_t blocks_per_group = 0;
};

// Parsed and validated journal superblock fields (all multi-byte values are
// converted to host byte order).
struct SuperblockInfo {
    uint32_t magic = 0;
    uint32_t block_type = 0;      // 3 (v1) or 4 (v2)
    uint32_t header_sequence = 0;
    uint32_t blocksize = 0;
    uint32_t maxlen = 0;
    std::array<uint8_t, kUuidSize> uuid{};
    uint32_t feature_compat = 0;
    uint32_t feature_incompat = 0;
    uint32_t feature_ro_compat = 0;
    uint32_t head = 0;
    uint32_t tail = 0;
    uint32_t first = 0;
    uint32_t sequence = 0;       // s_sequence: highest transaction id
    uint32_t start = 0;          // s_start: scan origin (journal-relative block)
    uint32_t errno_value = 0;
    uint8_t checksum_type = 0;
    uint32_t stored_superblock_checksum = 0;
    uint32_t computed_superblock_checksum = 0;
};

// One validated tag (one journaled data block -> one replay target).
struct TagInfo {
    uint64_t target_block = 0;   // t_blocknr | t_blocknr_high << 32
    uint32_t flags = 0;
    uint32_t stored_checksum = 0;
    uint32_t computed_checksum = 0;
    uint32_t descriptor_block = 0; // journal-relative block index of descriptor
    uint32_t data_block = 0;       // journal-relative block index of data slot
    uint32_t tag_index = 0;         // ordinal within the descriptor
    bool same_uuid = true;
    bool escaped = false;          // first 4 on-disk bytes were magic -> zeroed
    bool last_tag = false;
    std::array<uint8_t, kUuidSize> inline_uuid{}; // valid when !same_uuid
};

// One revoke record parsed from a REVOKE block.
struct RevokeInfo {
    uint64_t revoked_block = 0;
    uint32_t revoke_sequence = 0; // h_sequence of the enclosing transaction
};

// A complete, checksum-valid committed transaction.
struct TransactionInfo {
    uint32_t sequence = 0;
    uint32_t descriptor_block = 0;
    uint32_t commit_block = 0;
    bool has_revoke_block = false;
    uint32_t revoke_block = 0;
    uint32_t revoke_count_bytes = 0; // validated r_count
    std::vector<TagInfo> tags;
    std::vector<RevokeInfo> revokes;
};

// A replay target that survived revocation filtering and the safety audit.
struct AuditedTarget {
    uint64_t block = 0;
    uint32_t transaction_sequence = 0;
    uint32_t tag_index = 0;
    bool escaped = false;
};

// A target present in a committed transaction but suppressed because a later
// higher-sequence revoke block revokes it.
struct SuppressedTarget {
    uint64_t block = 0;
    uint32_t transaction_sequence = 0;
    uint32_t revoke_sequence = 0;
};

// Full verdict of one verification run.
struct Report {
    Error error = Error::Ok;
    std::string error_message;
    uint64_t error_block = 0;   // journal-relative block index associated with error
    uint64_t error_offset = 0; // byte offset within that block / image

    SuperblockInfo superblock;
    std::vector<TransactionInfo> transactions;
    std::vector<AuditedTarget> accepted_targets;
    std::vector<SuppressedTarget> suppressed_targets;
    std::vector<std::string> warnings;

    uint64_t ring_blocks_scanned = 0;
    bool has_complete_transaction = false;

    bool ok() const noexcept { return error == Error::Ok; }
};

// Human-readable name for an error code (stable, English, suitable for logs).
const char* error_string(Error error) noexcept;

// Verify a raw JBD2 journal image.  `image` points at `image_size` bytes of
// the journal device/file image; the superblock must start at byte 0.  The
// call is purely read-only and thread-safe with respect to the inputs.
Report verify_jbd2_image(const uint8_t* image, std::size_t image_size,
                         const AuditPolicy& policy);

// Convenience overload for contiguous byte containers.
Report verify_jbd2_image(const std::vector<uint8_t>& image,
                         const AuditPolicy& policy);

// Restore the JBD2 magic at the start of an escaped data block in place.
// During journal write, a data block whose first four bytes equal
// 0xC03B3998 is stored with those bytes zeroed and the tag ESCAPE flag set;
// kernel replay writes the magic back before placing the block in the
// filesystem.  `block` must point at `block_size` writable bytes.
void restore_escaped_magic(uint8_t* block, std::size_t block_size) noexcept;

// Build the standard conservative protected ranges for a filesystem with the
// given block size, blocks-per-group and total block count: boot sector block plus the primary
// ext4 superblock block (byte offset 1024), and the sparse-superblock backup
// locations for groups that are powers of 3/5/7 (plus group 1).  The returned
// ranges are half-open and de-duplicated; the caller may append them to
// AuditPolicy::protected_ranges.
std::vector<BlockRange> default_ext4_protected_ranges(
    uint32_t fs_block_size, uint32_t blocks_per_group,
    uint64_t fs_total_blocks);

} // namespace jbd2

#endif // JBD2_JBD2_HPP
