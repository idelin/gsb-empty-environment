#include "jbd2audit/jbd2audit.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

namespace jbd2audit {
namespace {

// ---- On-disk layout constants (all integers big endian) --------------------

constexpr std::size_t kHeaderSize = 12;        // journal_header_s
constexpr std::size_t kTag3Size = 16;          // journal_block_tag3_t
constexpr std::size_t kUuidSize = 16;
constexpr std::size_t kTailSize = 4;           // journal_block_tail_s

// journal_superblock_s field offsets (pre fast-commit layout, 1024 bytes).
constexpr std::size_t kSbBlocksize = 0x0C;
constexpr std::size_t kSbMaxlen = 0x10;
constexpr std::size_t kSbFirst = 0x14;
constexpr std::size_t kSbSequence = 0x18;
constexpr std::size_t kSbStart = 0x1C;
constexpr std::size_t kSbFeatureCompat = 0x24;
constexpr std::size_t kSbFeatureIncompat = 0x28;
constexpr std::size_t kSbFeatureRoCompat = 0x2C;
constexpr std::size_t kSbUuid = 0x30;
constexpr std::size_t kSbChecksumType = 0x190;
constexpr std::size_t kSbChecksum = 0x1A2;

constexpr std::size_t kRevokeHeaderSize = 16;  // journal_revoke_header_s

std::string ToHex(uint32_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << std::setw(8) << std::setfill('0') << value;
  return out.str();
}

// Bounds-checked big-endian reader over the raw journal image.
class Reader {
 public:
  explicit Reader(const uint8_t* base) : base_(base) {}

  uint32_t Be32(std::size_t offset) const {
    return (static_cast<uint32_t>(base_[offset]) << 24) |
           (static_cast<uint32_t>(base_[offset + 1]) << 16) |
           (static_cast<uint32_t>(base_[offset + 2]) << 8) |
           static_cast<uint32_t>(base_[offset + 3]);
  }

  uint16_t Be16(std::size_t offset) const {
    return static_cast<uint16_t>((static_cast<uint32_t>(base_[offset]) << 8) |
                                 static_cast<uint32_t>(base_[offset + 1]));
  }

  uint64_t Be64(std::size_t offset) const {
    return (static_cast<uint64_t>(Be32(offset)) << 32) |
           static_cast<uint64_t>(Be32(offset + 4));
  }

  const uint8_t* At(std::size_t offset) const { return base_ + offset; }
  uint8_t U8(std::size_t offset) const { return base_[offset]; }

 private:
  const uint8_t* base_;
};

struct Parser {
  const std::vector<uint8_t>& image;
  const AuditConfig& config;
  AuditReport& report;

  uint32_t blocksize = 0;
  uint32_t maxlen = 0;
  uint32_t first = 0;
  uint32_t start = 0;
  uint32_t feature = 0;
  bool csum_v3 = false;
  bool feature_64bit = false;
  std::array<uint8_t, kUuidSize> uuid{};
  uint32_t uuid_seed = 0;

  bool failed = false;
  uint32_t expected_sequence = 0;
  std::set<uint64_t> seen_blocks;

  Parser(const std::vector<uint8_t>& img, const AuditConfig& cfg, AuditReport& rep)
      : image(img), config(cfg), report(rep) {}

  AuditStatus Fail(AuditStatus status, std::string message, uint64_t block = 0,
                   uint32_t sequence = 0) {
    if (!failed) {
      failed = true;
      report.status = status;
      report.error.status = status;
      report.error.message = std::move(message);
      report.error.journal_block = block;
      report.error.sequence = sequence;
    }
    return status;
  }

  Reader BlockReader(uint64_t block_index) const {
    const std::size_t offset =
        static_cast<std::size_t>(block_index) * static_cast<std::size_t>(blocksize);
    return Reader(image.data() + offset);
  }

  // CRC of a whole journal block tail: crc32c(uuid_seed, block[0..bs-4]).
  uint32_t BlockTailCrc(uint64_t block_index) const {
    const std::size_t offset =
        static_cast<std::size_t>(block_index) * static_cast<std::size_t>(blocksize);
    return Crc32C(uuid_seed, image.data() + offset,
                  static_cast<std::size_t>(blocksize) - kTailSize);
  }

  uint32_t StoredTailCrc(uint64_t block_index) const {
    const std::size_t offset =
        static_cast<std::size_t>(block_index) * static_cast<std::size_t>(blocksize);
    return Reader(image.data() + offset).Be32(blocksize - kTailSize);
  }

  bool CheckTarget(uint64_t target, uint64_t source_block, uint32_t sequence) {
    if (target >= config.fs_block_count) {
      Fail(AuditStatus::kTargetOutOfBounds,
           "descriptor tag target block " + std::to_string(target) +
               " exceeds main file system block count " +
               std::to_string(config.fs_block_count),
           source_block, sequence);
      return false;
    }
    if (target == 0) {
      Fail(AuditStatus::kProtectedBlockWrite,
           "descriptor tag attempts to overwrite protected superblock 0",
           source_block, sequence);
      return false;
    }
    if (std::find(config.extra_protected_blocks.begin(),
                  config.extra_protected_blocks.end(),
                  target) != config.extra_protected_blocks.end()) {
      Fail(AuditStatus::kProtectedBlockWrite,
           "descriptor tag attempts to overwrite protected block " +
               std::to_string(target),
           source_block, sequence);
      return false;
    }
    if (config.journal_blocks != 0 && target >= config.journal_start_block &&
        target < config.journal_start_block + config.journal_blocks) {
      Fail(AuditStatus::kJournalSelfReference,
           "descriptor target " + std::to_string(target) +
               " lies inside the journal region (replay self-reference loop)",
           source_block, sequence);
      return false;
    }
    return true;
  }

  AuditStatus ParseSuperblock() {
    if (image.size() < kSbChecksum + kTailSize) {
      return Fail(AuditStatus::kTruncatedImage,
                  "journal image does not contain a full superblock");
    }
    Reader sb(image.data());
    if (sb.Be32(0) != kJournalMagic) {
      return Fail(AuditStatus::kBadMagic,
                  "bad journal magic " + ToHex(sb.Be32(0)));
    }
    if (sb.Be32(4) != static_cast<uint32_t>(BlockType::kSuperblockV2)) {
      return Fail(AuditStatus::kBadSuperblockType,
                  "block 0 type " + std::to_string(sb.Be32(4)) +
                      " is not JBD2_SUPERBLOCK_V2 (4)");
    }
    if (sb.Be32(8) != 0) {
      return Fail(AuditStatus::kBadSuperblockSequence,
                  "superblock h_sequence must be zero, got " +
                      std::to_string(sb.Be32(8)));
    }

    blocksize = sb.Be32(kSbBlocksize);
    if (blocksize < 1024 || blocksize > 65536 || (blocksize & (blocksize - 1)) != 0) {
      return Fail(AuditStatus::kBadBlockSize,
                  "s_blocksize " + std::to_string(blocksize) +
                      " must be a power of two in [1024,65536]");
    }
    maxlen = sb.Be32(kSbMaxlen);
    if (maxlen == 0) {
      return Fail(AuditStatus::kBadMaxLen, "s_maxlen must be non-zero");
    }
    const std::size_t needed =
        static_cast<std::size_t>(maxlen) * static_cast<std::size_t>(blocksize);
    if (needed > image.size()) {
      return Fail(AuditStatus::kBadMaxLen,
                  "s_maxlen " + std::to_string(maxlen) +
                      " blocks exceed journal image size");
    }
    first = sb.Be32(kSbFirst);
    if (first < 1 || first >= maxlen) {
      return Fail(AuditStatus::kBadFirst,
                  "s_first " + std::to_string(first) +
                      " must satisfy 1 <= s_first < s_maxlen");
    }
    start = sb.Be32(kSbStart);
    if (start < first || start >= maxlen) {
      return Fail(AuditStatus::kBadStart,
                  "s_start " + std::to_string(start) +
                      " must lie in [s_first, s_maxlen)");
    }
    expected_sequence = sb.Be32(kSbSequence);
    if (expected_sequence == 0) {
      return Fail(AuditStatus::kBadSequence, "s_sequence must not be zero");
    }

    if (sb.Be32(kSbFeatureCompat) != 0 || sb.Be32(kSbFeatureRoCompat) != 0) {
      return Fail(AuditStatus::kUnsupportedFeatures,
                  "unknown compatible/read-only feature flags present");
    }
    feature = sb.Be32(kSbFeatureIncompat);
    const uint32_t known = kFeatureIncompat64Bit | kFeatureIncompatChecksumV3;
    if ((feature & ~known) != 0) {
      return Fail(AuditStatus::kUnsupportedFeatures,
                  "unknown s_feature_incompat bits " + ToHex(feature & ~known));
    }
    csum_v3 = (feature & kFeatureIncompatChecksumV3) != 0;
    feature_64bit = (feature & kFeatureIncompat64Bit) != 0;
    if (csum_v3 && !feature_64bit) {
      return Fail(AuditStatus::kChecksumDowngrade,
                  "CSUM_V3 requires the 64BIT incompat feature");
    }
    const uint8_t checksum_type = image[kSbChecksumType];
    if (csum_v3 && checksum_type != 3) {
      return Fail(AuditStatus::kChecksumDowngrade,
                  "CSUM_V3 enabled but s_checksum_type is " +
                      std::to_string(static_cast<unsigned>(checksum_type)) +
                      " instead of 3 (illegal checksum downgrade)");
    }

    std::memcpy(uuid.data(), image.data() + kSbUuid, kUuidSize);
    uuid_seed = Crc32C(0xFFFFFFFFU, uuid.data(), kUuidSize);

    if (csum_v3) {
      const uint32_t stored = sb.Be32(kSbChecksum);
      std::vector<uint8_t> block(image.data(),
                                 image.data() + static_cast<std::size_t>(blocksize));
      block[kSbChecksum] = 0;
      block[kSbChecksum + 1] = 0;
      block[kSbChecksum + 2] = 0;
      block[kSbChecksum + 3] = 0;
      const uint32_t actual = Crc32C(0xFFFFFFFFU, block.data(), block.size());
      if (actual != stored) {
        return Fail(AuditStatus::kSuperblockChecksumMismatch,
                    "superblock CRC32C mismatch: stored " + ToHex(stored) +
                        " computed " + ToHex(actual));
      }
    }

    report.blocksize = blocksize;
    report.maxlen = maxlen;
    report.first = first;
    report.first_sequence = expected_sequence;
    report.start = start;
    report.feature_incompat = feature;
    std::memcpy(report.uuid, uuid.data(), kUuidSize);
    return AuditStatus::kOk;
  }

  bool CheckBlockHeader(uint64_t block_index, uint32_t sequence, BlockType type) {
    if (block_index >= maxlen) {
      Fail(AuditStatus::kRingOverflow, "ring cursor left [0,s_maxlen)");
      return false;
    }
    if (!seen_blocks.insert(block_index).second) {
      Fail(AuditStatus::kRingOverflow,
           "journal block " + std::to_string(block_index) +
               " visited twice, malformed ring",
           block_index, sequence);
      return false;
    }
    const Reader hdr = BlockReader(block_index);
    if (hdr.Be32(0) != kJournalMagic) {
      Fail(AuditStatus::kBadMagic,
           "bad magic " + ToHex(hdr.Be32(0)) + " in journal block " +
               std::to_string(block_index),
           block_index, sequence);
      return false;
    }
    const uint32_t actual_type = hdr.Be32(4);
    if (actual_type != static_cast<uint32_t>(type)) {
      Fail(AuditStatus::kBlockHeaderMismatch,
           "journal block " + std::to_string(block_index) + " has type " +
               std::to_string(actual_type) + ", expected " +
               std::to_string(static_cast<uint32_t>(type)),
           block_index, sequence);
      return false;
    }
    const uint32_t actual_sequence = hdr.Be32(8);
    if (actual_sequence != sequence) {
      Fail(AuditStatus::kSequenceJump,
           "journal block " + std::to_string(block_index) + " sequence " +
               std::to_string(actual_sequence) + " != expected " +
               std::to_string(sequence),
           block_index, sequence);
      return false;
    }
    return true;
  }

  uint64_t NextBlock(uint64_t block_index) const {
    const uint64_t next = block_index + 1;
    return next >= maxlen ? first : next;
  }

  bool CheckTail(uint64_t block_index, AuditStatus on_error, uint32_t sequence) {
    const uint32_t stored = StoredTailCrc(block_index);
    const uint32_t actual = BlockTailCrc(block_index);
    if (stored != actual) {
      Fail(on_error,
           "block " + std::to_string(block_index) + " tail CRC32C mismatch: stored " +
               ToHex(stored) + " computed " + ToHex(actual),
           block_index, sequence);
      return false;
    }
    return true;
  }

  // Consume one descriptor block (possibly chained).  On entry the header has
  // already been validated.  payload_cursor returns the block after the last
  // data/escape payload, ready for either the commit block or another revoke.
  bool ParseDescriptorChain(uint64_t first_desc, uint32_t sequence,
                            TransactionInfo& txn, uint64_t& payload_cursor) {
    struct RawTag {
      TagInfo info;
      uint64_t descriptor_block = 0;
    };
    std::vector<RawTag> raw_tags;

    // Phase 1: walk every descriptor block in the chain, collecting tag
    // metadata only.  Descriptor blocks are contiguous on the ring; payload
    // blocks start only after the block carrying LAST_TAG.
    uint64_t desc = first_desc;
    bool saw_last = false;
    while (true) {
      if (!CheckBlockHeader(desc, sequence, BlockType::kDescriptor)) {
        return false;
      }
      const Reader blk = BlockReader(desc);
      std::size_t offset = kHeaderSize;
      const std::size_t tag_region_end =
          static_cast<std::size_t>(blocksize) - kTailSize;

      while (offset + kTag3Size <= tag_region_end) {
        const uint32_t low = blk.Be32(offset);
        const uint32_t flags_raw = blk.Be32(offset + 4);
        const uint16_t flags = static_cast<uint16_t>(flags_raw & 0xFFFFU);
        const uint32_t high = blk.Be32(offset + 8);
        const uint32_t tag_checksum = blk.Be32(offset + 12);
        offset += kTag3Size;

        if ((flags & ~kTagFlagKnownMask) != 0) {
          Fail(AuditStatus::kUnknownTagFlag,
               "unknown descriptor tag flag bits " + ToHex(flags_raw), desc,
               sequence);
          return false;
        }
        if (!feature_64bit && high != 0) {
          Fail(AuditStatus::kUnknownTagFlag,
               "64-bit tag target without 64BIT feature", desc, sequence);
          return false;
        }

        TagInfo tag{};
        tag.target_block =
            (static_cast<uint64_t>(high) << 32) | static_cast<uint64_t>(low);
        tag.flags = flags;
        tag.checksum = tag_checksum;
        tag.escape = (flags & kTagFlagEscape) != 0;
        tag.same_uuid = (flags & kTagFlagSameUuid) != 0;
        tag.deleted = (flags & kTagFlagDeleted) != 0;
        tag.last_tag = (flags & kTagFlagLastTag) != 0;

        if (!tag.same_uuid) {
          if (offset + kUuidSize > tag_region_end) {
            Fail(AuditStatus::kTagUuidMismatch,
                 "foreign-UUID tag has no room for UUID", desc, sequence);
            return false;
          }
          if (std::memcmp(blk.At(offset), uuid.data(), kUuidSize) != 0) {
            Fail(AuditStatus::kTagUuidMismatch,
                 "descriptor tag carries a foreign journal UUID", desc, sequence);
            return false;
          }
          offset += kUuidSize;
        }
        if (!CheckTarget(tag.target_block, desc, sequence)) {
          return false;
        }
        raw_tags.push_back(RawTag{tag, desc});
        if (tag.last_tag) {
          saw_last = true;
          break;
        }
      }

      if (!CheckTail(desc, AuditStatus::kDescriptorTailMismatch, sequence)) {
        return false;
      }
      if (saw_last) {
        break;
      }

      const uint64_t next_desc = NextBlock(desc);
      if (next_desc >= maxlen || seen_blocks.count(next_desc) != 0) {
        Fail(AuditStatus::kRingOverflow,
             "descriptor chain truncated before LAST_TAG", desc, sequence);
        return false;
      }
      const Reader next_hdr = BlockReader(next_desc);
      if (next_hdr.Be32(0) != kJournalMagic ||
          next_hdr.Be32(4) != static_cast<uint32_t>(BlockType::kDescriptor) ||
          next_hdr.Be32(8) != sequence) {
        Fail(AuditStatus::kBlockHeaderMismatch,
             "descriptor block not continued by another descriptor block",
             next_desc, sequence);
        return false;
      }
      desc = next_desc;
    }

    // Phase 2: payload blocks follow the final descriptor block in tag order.
    uint64_t cursor = desc;
    std::array<uint8_t, kUuidSize + 4> seed{};
    std::memcpy(seed.data(), uuid.data(), kUuidSize);
    seed[kUuidSize] = static_cast<uint8_t>((sequence >> 24) & 0xFFU);
    seed[kUuidSize + 1] = static_cast<uint8_t>((sequence >> 16) & 0xFFU);
    seed[kUuidSize + 2] = static_cast<uint8_t>((sequence >> 8) & 0xFFU);
    seed[kUuidSize + 3] = static_cast<uint8_t>(sequence & 0xFFU);
    uint32_t running_crc = Crc32C(0xFFFFFFFFU, seed.data(), seed.size());

    for (const RawTag& raw : raw_tags) {
      TagInfo tag = raw.info;
      if (tag.deleted) {
        txn.tags.push_back(tag);
        continue;
      }
      uint64_t payload = NextBlock(cursor);
      if (tag.escape) {
        const uint64_t escape = payload;
        if (!CheckBlockHeader(escape, sequence, BlockType::kDescriptor)) {
          Fail(AuditStatus::kEscapeHeaderMismatch,
               "ESCAPE header block magic/type/sequence mismatch", escape,
               sequence);
          return false;
        }
        payload = NextBlock(escape);
      }
      if (payload >= maxlen) {
        Fail(AuditStatus::kRingOverflow, "data payload left journal ring",
             payload, sequence);
        return false;
      }
      if (!seen_blocks.insert(payload).second) {
        Fail(AuditStatus::kRingOverflow,
             "data payload block " + std::to_string(payload) + " reused",
             payload, sequence);
        return false;
      }
      const std::size_t payload_offset =
          static_cast<std::size_t>(payload) * static_cast<std::size_t>(blocksize);
      running_crc = Crc32C(running_crc, image.data() + payload_offset,
                           static_cast<std::size_t>(blocksize));
      if (running_crc != tag.checksum) {
        Fail(AuditStatus::kTagChecksumMismatch,
             "data block " + std::to_string(payload) +
                 " tag CRC32C mismatch: tag " + ToHex(tag.checksum) +
                 " computed " + ToHex(running_crc),
             payload, sequence);
        return false;
      }
      cursor = payload;
      txn.tags.push_back(tag);
    }

    payload_cursor = cursor;
    return true;
  }

  bool ParseRevokeBlocks(uint64_t first_revoke, uint32_t sequence,
                         TransactionInfo& txn, uint64_t& cursor) {
    uint64_t block_index = first_revoke;
    while (true) {
      if (!CheckBlockHeader(block_index, sequence, BlockType::kRevoke)) {
        return false;
      }
      const Reader blk = BlockReader(block_index);
      const uint32_t count = blk.Be32(kHeaderSize);
      if (count < kRevokeHeaderSize ||
          count > static_cast<uint32_t>(blocksize) - static_cast<uint32_t>(kTailSize) ||
          (count % 8) != 0) {
        Fail(AuditStatus::kRevokeCountRange,
             "revoke block r_count " + std::to_string(count) +
                 " out of range [16, blocksize-4] or not 8-byte aligned",
             block_index, sequence);
        return false;
      }
      if (!CheckTail(block_index, AuditStatus::kRevokeTailMismatch, sequence)) {
        return false;
      }
      const std::size_t entries = (static_cast<std::size_t>(count) - kRevokeHeaderSize) / 8;
      for (std::size_t i = 0; i < entries; ++i) {
        const std::size_t off = kRevokeHeaderSize + i * 8;
        const uint64_t revoked = blk.Be64(off);
        if (revoked >= config.fs_block_count) {
          Fail(AuditStatus::kRevokedTargetOutOfBounds,
               "revoked block number " + std::to_string(revoked) +
                   " exceeds main file system block count",
               block_index, sequence);
          return false;
        }
        txn.revoke_blocks.push_back(revoked);
      }

      // A following block of the same transaction and same type continues the
      // revoke list; otherwise the revoke chain ends here.
      const uint64_t peek = NextBlock(block_index);
      if (peek >= maxlen || seen_blocks.count(peek) != 0) {
        cursor = block_index;
        return true;
      }
      const Reader next_hdr = BlockReader(peek);
      if (next_hdr.Be32(0) == kJournalMagic &&
          next_hdr.Be32(4) == static_cast<uint32_t>(BlockType::kRevoke) &&
          next_hdr.Be32(8) == sequence) {
        block_index = peek;
      } else {
        cursor = block_index;
        return true;
      }
    }
  }

  bool ParseCommitBlock(uint64_t commit, uint32_t sequence, TransactionInfo& txn) {
    if (!CheckBlockHeader(commit, sequence, BlockType::kCommit)) {
      return false;
    }
    const Reader blk = BlockReader(commit);
    const uint32_t stored_commit_crc = blk.Be32(kHeaderSize);
    const uint64_t seconds = blk.Be64(kHeaderSize + 4);
    const uint32_t nanoseconds = blk.Be32(kHeaderSize + 12);

    // The commit header embeds the transaction-wide checksum: crc32c over the
    // UUID followed by the big-endian sequence number.
    std::array<uint8_t, kUuidSize + 4> seed{};
    std::memcpy(seed.data(), uuid.data(), kUuidSize);
    seed[kUuidSize] = static_cast<uint8_t>((sequence >> 24) & 0xFFU);
    seed[kUuidSize + 1] = static_cast<uint8_t>((sequence >> 16) & 0xFFU);
    seed[kUuidSize + 2] = static_cast<uint8_t>((sequence >> 8) & 0xFFU);
    seed[kUuidSize + 3] = static_cast<uint8_t>(sequence & 0xFFU);
    const uint32_t expected_commit_crc =
        Crc32C(0xFFFFFFFFU, seed.data(), seed.size());
    if (stored_commit_crc != expected_commit_crc) {
      Fail(AuditStatus::kCommitChecksumMismatch,
           "commit block transaction CRC32C mismatch: stored " +
               ToHex(stored_commit_crc) + " computed " + ToHex(expected_commit_crc),
           commit, sequence);
      return false;
    }
    if (!CheckTail(commit, AuditStatus::kCommitTailMismatch, sequence)) {
      return false;
    }
    if (seconds == 0 || nanoseconds >= 1'000'000'000U) {
      Fail(AuditStatus::kCommitTimeInvalid,
           "commit timestamp seconds=" + std::to_string(seconds) +
               " nanoseconds=" + std::to_string(nanoseconds) + " is illegal",
           commit, sequence);
      return false;
    }
    txn.committed = true;
    txn.commit_block = commit;
    txn.commit_checksum = stored_commit_crc;
    txn.commit_seconds = seconds;
    txn.commit_nanoseconds = nanoseconds;
    return true;
  }

  AuditStatus WalkRing() {
    uint64_t cursor = start;
    // Blocks reachable from s_start while wrapping through [first, maxlen).
    // The span [first, start) is only reachable after a full wrap and is not
    // part of the current log tail.
    const std::size_t ring_capacity =
        static_cast<std::size_t>(maxlen) - static_cast<std::size_t>(start);

    while (seen_blocks.size() < ring_capacity) {
      if (cursor >= maxlen || seen_blocks.count(cursor) != 0) {
        break;
      }
      const Reader hdr = BlockReader(cursor);
      if (hdr.Be32(0) != kJournalMagic) {
        // An unused (zeroed) tail block ends the log cleanly; anything else is
        // a genuine corruption attempt.
        bool all_zero = true;
        const Reader blk = BlockReader(cursor);
        for (uint32_t i = 0; i < blocksize; ++i) {
          if (blk.U8(i) != 0) {
            all_zero = false;
            break;
          }
        }
        if (all_zero) {
          break;
        }
        return Fail(AuditStatus::kBadMagic,
                    "bad magic at ring block " + std::to_string(cursor), cursor,
                    expected_sequence);
      }
      const uint32_t type = hdr.Be32(4);
      const uint32_t sequence = hdr.Be32(8);
      if (sequence != expected_sequence) {
        return Fail(AuditStatus::kSequenceJump,
                    "transaction sequence " + std::to_string(sequence) +
                        " != expected " + std::to_string(expected_sequence) +
                        " (replay of stale/jumped transaction)",
                    cursor, sequence);
      }

      TransactionInfo txn{};
      txn.sequence = sequence;
      txn.descriptor_block = cursor;

      // Optional revoke blocks precede the descriptor block.
      if (type == static_cast<uint32_t>(BlockType::kRevoke)) {
        uint64_t last_revoke = cursor;
        if (!ParseRevokeBlocks(cursor, sequence, txn, last_revoke)) {
          return report.status;
        }
        const uint64_t after_revoke = NextBlock(last_revoke);
        if (after_revoke >= maxlen || seen_blocks.count(after_revoke) != 0) {
          return FinishTruncated(txn);
        }
        const Reader desc_hdr = BlockReader(after_revoke);
        if (desc_hdr.Be32(0) != kJournalMagic ||
            desc_hdr.Be32(4) != static_cast<uint32_t>(BlockType::kDescriptor) ||
            desc_hdr.Be32(8) != sequence) {
          return Fail(AuditStatus::kBlockHeaderMismatch,
                      "revoke block chain is not followed by the descriptor block",
                      after_revoke, sequence);
        }
        cursor = after_revoke;
      } else if (type != static_cast<uint32_t>(BlockType::kDescriptor)) {
        return Fail(AuditStatus::kUnknownBlockType,
                    "transaction must start with a revoke or descriptor block, got type " +
                        std::to_string(type),
                    cursor, sequence);
      }

      const uint64_t descriptor = cursor;
      uint64_t payload_cursor = cursor;
      if (!ParseDescriptorChain(descriptor, sequence, txn, payload_cursor)) {
        return report.status;
      }
      cursor = NextBlock(payload_cursor);

      if (cursor >= maxlen || seen_blocks.count(cursor) != 0) {
        return FinishTruncated(txn);
      }
      const Reader commit_hdr = BlockReader(cursor);
      if (commit_hdr.Be32(0) != kJournalMagic ||
          commit_hdr.Be32(4) != static_cast<uint32_t>(BlockType::kCommit)) {
        return FinishTruncated(txn);
      }
      if (!ParseCommitBlock(cursor, sequence, txn)) {
        return report.status;
      }

      report.transactions.push_back(std::move(txn));
      expected_sequence = sequence + 1;  // Natural uint32 wrap at 2^32.
      cursor = NextBlock(cursor);
    }
    return AuditStatus::kOk;
  }

  AuditStatus FinishTruncated(const TransactionInfo& txn) {
    report.uncommitted_transactions.push_back(txn.sequence);
    report.transactions.push_back(txn);
    if (config.reject_uncommitted) {
      return Fail(AuditStatus::kUncommittedTransaction,
                  "transaction " + std::to_string(txn.sequence) +
                      " has no commit block (uncommitted truncated transaction)");
    }
    return AuditStatus::kOk;
  }

  // Apply JBD2 recovery semantics: a revoke for block B at sequence R
  // suppresses every tag writing B in a transaction with sequence >= R.
  // Among surviving writes, the highest sequence wins each target block.
  void BuildEffectiveReplay() {
    std::map<uint64_t, uint32_t> revoke_at;
    for (const TransactionInfo& txn : report.transactions) {
      for (uint64_t block : txn.revoke_blocks) {
        auto it = revoke_at.find(block);
        if (it == revoke_at.end() || SequenceLess(it->second, txn.sequence)) {
          revoke_at[block] = txn.sequence;
        }
      }
    }

    struct Winner {
      uint32_t sequence;
      uint32_t crc;
    };
    std::map<uint64_t, Winner> winners;
    for (const TransactionInfo& txn : report.transactions) {
      if (!txn.committed) {
        continue;
      }
      for (const TagInfo& tag : txn.tags) {
        if (tag.deleted) {
          continue;
        }
        auto revoked = revoke_at.find(tag.target_block);
        if (revoked != revoke_at.end() &&
            !SequenceLess(txn.sequence, revoked->second)) {
          if (std::find(report.revoked_targets.begin(), report.revoked_targets.end(),
                        tag.target_block) == report.revoked_targets.end()) {
            report.revoked_targets.push_back(tag.target_block);
          }
          continue;
        }
        auto it = winners.find(tag.target_block);
        if (it == winners.end() || SequenceLess(it->second.sequence, txn.sequence)) {
          winners[tag.target_block] = Winner{txn.sequence, tag.checksum};
        }
      }
    }

    report.effective_replay.clear();
    for (const auto& entry : winners) {
      ReplayEntry replay{};
      replay.target_block = entry.first;
      replay.sequence = entry.second.sequence;
      replay.data_crc32c = entry.second.crc;
      report.effective_replay.push_back(replay);
    }
  }

  // Circular sequence comparison: a < b in JBD2 transaction-number space.
  static bool SequenceLess(uint32_t a, uint32_t b) {
    return static_cast<int32_t>(b - a) > 0;
  }
};

}  // namespace

AuditReport AuditJournal(const std::vector<uint8_t>& journal_image,
                         const AuditConfig& config) {
  AuditReport report{};
  Parser parser(journal_image, config, report);
  if (parser.ParseSuperblock() != AuditStatus::kOk) {
    return report;
  }
  if (parser.WalkRing() != AuditStatus::kOk) {
    return report;
  }
  parser.BuildEffectiveReplay();
  report.status = AuditStatus::kOk;
  return report;
}

const char* ToString(AuditStatus status) {
  switch (status) {
    case AuditStatus::kOk:
      return "ok";
    case AuditStatus::kTruncatedImage:
      return "truncated-image";
    case AuditStatus::kBadMagic:
      return "bad-magic";
    case AuditStatus::kBadSuperblockType:
      return "bad-superblock-type";
    case AuditStatus::kBadSuperblockSequence:
      return "bad-superblock-sequence";
    case AuditStatus::kBadBlockSize:
      return "bad-blocksize";
    case AuditStatus::kBadMaxLen:
      return "bad-maxlen";
    case AuditStatus::kBadFirst:
      return "bad-first";
    case AuditStatus::kBadStart:
      return "bad-start";
    case AuditStatus::kBadSequence:
      return "bad-sequence";
    case AuditStatus::kUnsupportedFeatures:
      return "unsupported-features";
    case AuditStatus::kChecksumDowngrade:
      return "checksum-downgrade";
    case AuditStatus::kSuperblockChecksumMismatch:
      return "superblock-checksum-mismatch";
    case AuditStatus::kBlockHeaderMismatch:
      return "block-header-mismatch";
    case AuditStatus::kSequenceJump:
      return "sequence-jump";
    case AuditStatus::kDescriptorTailMismatch:
      return "descriptor-tail-mismatch";
    case AuditStatus::kTagChecksumMismatch:
      return "tag-checksum-mismatch";
    case AuditStatus::kUnknownTagFlag:
      return "unknown-tag-flag";
    case AuditStatus::kTagUuidMismatch:
      return "tag-uuid-mismatch";
    case AuditStatus::kEscapeHeaderMismatch:
      return "escape-header-mismatch";
    case AuditStatus::kRevokeCountRange:
      return "revoke-count-range";
    case AuditStatus::kRevokeTailMismatch:
      return "revoke-tail-mismatch";
    case AuditStatus::kCommitTailMismatch:
      return "commit-tail-mismatch";
    case AuditStatus::kCommitChecksumMismatch:
      return "commit-checksum-mismatch";
    case AuditStatus::kCommitTimeInvalid:
      return "commit-time-invalid";
    case AuditStatus::kTargetOutOfBounds:
      return "target-out-of-bounds";
    case AuditStatus::kProtectedBlockWrite:
      return "protected-block-write";
    case AuditStatus::kJournalSelfReference:
      return "journal-self-reference";
    case AuditStatus::kUnknownBlockType:
      return "unknown-block-type";
    case AuditStatus::kRevokedTargetOutOfBounds:
      return "revoked-target-out-of-bounds";
    case AuditStatus::kUncommittedTransaction:
      return "uncommitted-transaction";
    case AuditStatus::kRingOverflow:
      return "ring-overflow";
  }
  return "unknown";
}

}  // namespace jbd2audit
