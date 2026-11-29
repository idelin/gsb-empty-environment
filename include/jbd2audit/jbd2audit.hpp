// SPDX-License-Identifier: MIT
//
// jbd2audit - offline integrity and transaction-safety auditor for the
// JBD2 (Journal Block Device 2) log embedded in an untrusted ext4 image.
//
// The library is self contained: it only depends on the C++17 standard
// library and implements the Castagnoli CRC32C variant used by Linux JBD2
// itself (no final XOR, running checksums are chained verbatim).
//
// All on-disk integers are big endian.  The auditor never touches the host
// file system: callers hand it a contiguous in-memory image of the journal
// device together with the geometry of the main file system.

#ifndef JBD2AUDIT_JBD2AUDIT_HPP
#define JBD2AUDIT_JBD2AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace jbd2audit {

// JBD2 common-header magic number, stored big endian.
inline constexpr uint32_t kJournalMagic = 0xC03B3998U;

// Values of journal_header_s::h_blocktype.
enum class BlockType : uint32_t {
  kDescriptor = 1,
  kCommit = 2,
  kSuperblockV2 = 4,
  kRevoke = 5,
};

// s_feature_incompat flags understood by the auditor.
inline constexpr uint32_t kFeatureIncompat64Bit = 0x02U;
inline constexpr uint32_t kFeatureIncompatChecksumV3 = 0x10U;

// journal_block_tag3_t flag bits.
inline constexpr uint16_t kTagFlagEscape = 0x0001U;
inline constexpr uint16_t kTagFlagSameUuid = 0x0002U;
inline constexpr uint16_t kTagFlagDeleted = 0x0004U;
inline constexpr uint16_t kTagFlagLastTag = 0x0008U;
inline constexpr uint16_t kTagFlagKnownMask = 0x000FU;

// Result codes returned by AuditJournal().  Every value other than kOk
// describes a concrete attack/illegal-condition class and is accompanied by
// a human readable AuditReport::error message.
enum class AuditStatus {
  kOk = 0,
  kTruncatedImage,
  kBadMagic,
  kBadSuperblockType,
  kBadSuperblockSequence,
  kBadBlockSize,
  kBadMaxLen,
  kBadFirst,
  kBadStart,
  kBadSequence,
  kUnsupportedFeatures,
  kChecksumDowngrade,
  kSuperblockChecksumMismatch,
  kBlockHeaderMismatch,
  kSequenceJump,
  kDescriptorTailMismatch,
  kTagChecksumMismatch,
  kUnknownTagFlag,
  kTagUuidMismatch,
  kEscapeHeaderMismatch,
  kRevokeCountRange,
  kRevokeTailMismatch,
  kCommitTailMismatch,
  kCommitChecksumMismatch,
  kCommitTimeInvalid,
  kTargetOutOfBounds,
  kProtectedBlockWrite,
  kJournalSelfReference,
  kUnknownBlockType,
  kRevokedTargetOutOfBounds,
  kUncommittedTransaction,
  kRingOverflow,
};

// Geometry / policy supplied by the host forensic pipeline.
struct AuditConfig {
  // Total number of blocks in the main (outer) file system.  Every tag target
  // and every revoked block number must be strictly smaller than this value.
  uint64_t fs_block_count = 0;

  // Absolute block number where the journal lives inside the main file
  // system.  Required to detect tags that replay into the journal itself
  // (self-reference loops).  Set to 0 together with journal_blocks=0 to
  // disable the check.
  uint64_t journal_start_block = 0;

  // Length of the in-main-fs journal region in blocks (0 disables).
  uint64_t journal_blocks = 0;

  // Extra main-fs blocks that must never be overwritten by replay, e.g. the
  // ext4 primary superblock location.  Block 0 is always protected.
  std::vector<uint64_t> extra_protected_blocks;

  // When true, a transaction whose commit block is missing (log truncation)
  // is reported as kUncommittedTransaction.  When false such a transaction is
  // merely recorded in AuditReport::uncommitted_transactions and AuditJournal
  // still returns kOk.  Defaults to true for a security admission gateway.
  bool reject_uncommitted = true;
};

// One descriptor tag, after validation.
struct TagInfo {
  uint64_t target_block = 0;
  uint32_t checksum = 0;
  uint16_t flags = 0;
  bool escape = false;
  bool same_uuid = false;
  bool deleted = false;
  bool last_tag = false;
};

// A fully parsed transaction on the ring.
struct TransactionInfo {
  uint32_t sequence = 0;
  uint64_t descriptor_block = 0;
  uint64_t commit_block = 0;
  bool committed = false;
  uint32_t commit_checksum = 0;
  uint64_t commit_seconds = 0;
  uint32_t commit_nanoseconds = 0;
  std::vector<uint64_t> revoke_blocks;
  std::vector<TagInfo> tags;
};

// One entry of the effective replay map built with JBD2 revoke semantics.
struct ReplayEntry {
  uint64_t target_block = 0;
  uint32_t sequence = 0;  // Transaction that wins the block.
  uint32_t data_crc32c = 0;
};

struct AuditError {
  AuditStatus status = AuditStatus::kOk;
  std::string message;
  uint64_t journal_block = 0;  // Offending block inside the journal image.
  uint32_t sequence = 0;       // Transaction context, when known.
};

struct AuditReport {
  AuditStatus status = AuditStatus::kOk;
  AuditError error;

  // Superblock geometry echoed back for the forensic record.
  uint32_t blocksize = 0;
  uint32_t maxlen = 0;
  uint32_t first = 0;
  uint32_t first_sequence = 0;
  uint32_t start = 0;
  uint32_t feature_incompat = 0;
  uint8_t uuid[16] = {};

  std::vector<TransactionInfo> transactions;

  // Targets that would actually be written to the main file system after
  // applying revoke semantics and dropping uncommitted transactions.
  std::vector<ReplayEntry> effective_replay;

  // Targets suppressed because a later (or same-sequence) revoke block
  // cancels them.
  std::vector<uint64_t> revoked_targets;

  // Sequences that started but never reached a commit block.
  std::vector<uint32_t> uncommitted_transactions;
};

// Castagnoli CRC32C (poly 0x1EDC6F41 reflected, init ~0, no final XOR) as
// used by JBD2.  crc may be chained with a previous run.  The Linux kernel
// stores the running value directly, hence there is deliberately no final
// inversion.
uint32_t Crc32C(uint32_t crc, const uint8_t* data, std::size_t length);

// Convenience overload for contiguous byte vectors.
uint32_t Crc32C(const std::vector<uint8_t>& data);

// Audit a JBD2 journal image.  The image must contain at least
// s_maxlen * s_blocksize bytes once the superblock has been parsed.  On any
// failure report.status carries the precise reason and report.error gives a
// diagnostic; already parsed transactions remain available.
AuditReport AuditJournal(const std::vector<uint8_t>& journal_image,
                         const AuditConfig& config);

const char* ToString(AuditStatus status);

}  // namespace jbd2audit

#endif  // JBD2AUDIT_JBD2AUDIT_HPP
