// SPDX-License-Identifier: MIT
#include "jbd2/jbd2.hpp"

#include <algorithm>
#include <cstring>
#include <exception>

#include "jbd2/crc32c.hpp"

namespace jbd2 {

namespace {

// journal_superblock_s field offsets (big-endian, see include/linux/jbd2.h).
constexpr std::size_t kSbOffBlocksize = 0x0C;
constexpr std::size_t kSbOffMaxlen = 0x10;
constexpr std::size_t kSbOffUuid = 0x14;
constexpr std::size_t kSbOffFeatureCompat = 0xEC;
constexpr std::size_t kSbOffFeatureIncompat = 0xF0;
constexpr std::size_t kSbOffFeatureRoCompat = 0xF4;
constexpr std::size_t kSbOffHead = 0xF8;
constexpr std::size_t kSbOffTail = 0xFC;
constexpr std::size_t kSbOffFirst = 0x100;
constexpr std::size_t kSbOffSequence = 0x104;
constexpr std::size_t kSbOffStart = 0x108;
constexpr std::size_t kSbOffErrno = 0x10C;
constexpr std::size_t kSbOffChecksumType = 0x110;
constexpr std::size_t kSbOffChecksum = 0x114;

constexpr uint32_t kMinBlocksize = 1024u;
constexpr uint32_t kMaxBlocksize = 65536u;
constexpr uint32_t kJbd2InitialCrc = 0xFFFFFFFFu; // kernel passes ~0

uint32_t load_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t load_be64(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(load_be32(p)) << 32) |
           static_cast<uint64_t>(load_be32(p + 4));
}

void store_be32(uint8_t* p, uint32_t value) noexcept {
    p[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(value & 0xFFu);
}

bool is_power_of_two(uint32_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

bool block_all_zero(const uint8_t* block, std::size_t length) noexcept {
    for (std::size_t i = 0; i < length; ++i) {
        if (block[i] != 0u) {
            return false;
        }
    }
    return true;
}

bool range_within(std::size_t offset, std::size_t length,
                 std::size_t total) noexcept {
    return offset <= total && length <= total - offset;
}

class Scanner {
public:
    Scanner(const uint8_t* image, std::size_t image_size,
            const AuditPolicy& policy)
        : image_(image), image_size_(image_size), policy_(policy) {}

    Report run() {
        if (image_ == nullptr) {
            return fail(Error::NullBuffer, "image pointer is null");
        }
        if (!parse_superblock()) {
            return report_;
        }
        if (policy_.fs_block_size != 0u && policy_.blocks_per_group != 0u &&
            policy_.fs_total_blocks != 0u) {
            auto_protected_ranges_ = default_ext4_protected_ranges(
                policy_.fs_block_size, policy_.blocks_per_group,
                policy_.fs_total_blocks);
        }
        if (!scan_transactions()) {
            return report_;
        }
        if (!audit_targets()) {
            return report_;
        }
        report_.error = Error::Ok;
        report_.error_message.clear();
        return report_;
    }

private:
    const uint8_t* image_;
    std::size_t image_size_;
    const AuditPolicy& policy_;
    Report report_;

    uint32_t blocksize_ = 0;
    uint32_t first_ = 0;
    uint32_t maxlen_ = 0;
    uint32_t csum_seed_ = 0;
    std::vector<BlockRange> auto_protected_ranges_;

    Report fail(Error code, const std::string& message, uint64_t block = 0,
                uint64_t offset = 0) {
        report_.error = code;
        report_.error_message = message;
        report_.error_block = block;
        report_.error_offset = offset;
        return report_;
    }

    bool fail_bool(Error code, const std::string& message, uint64_t block = 0,
                   uint64_t offset = 0) {
        fail(code, message, block, offset);
        return false;
    }

    // Return a pointer to the start of journal-relative block `index` when the
    // whole block lies inside the supplied image buffer.
    bool block_pointer(uint64_t index, const uint8_t*& pointer) const {
        const uint64_t byte_offset = index * static_cast<uint64_t>(blocksize_);
        if (byte_offset > static_cast<uint64_t>(image_size_)) {
            return false;
        }
        const std::size_t offset = static_cast<std::size_t>(byte_offset);
        if (!range_within(offset, static_cast<std::size_t>(blocksize_),
                          image_size_)) {
            return false;
        }
        pointer = image_ + offset;
        return true;
    }

    uint64_t ring_next(uint64_t index) const {
        return index + 1u >= static_cast<uint64_t>(maxlen_)
                   ? static_cast<uint64_t>(first_)
                   : index + 1u;
    }

    uint64_t ring_advance(uint64_t index, uint64_t steps) const {
        uint64_t current = index;
        for (uint64_t i = 0; i < steps; ++i) {
            current = ring_next(current);
        }
        return current;
    }

    bool parse_superblock() {
        SuperblockInfo& sb = report_.superblock;

        if (image_size_ < kSuperblockSize) {
            return fail_bool(Error::TruncatedImage,
                            "journal superblock needs 1024 bytes but image "
                            "has " + std::to_string(image_size_) + " bytes",
                            0, 0);
        }

        sb.magic = load_be32(image_ + 0);
        sb.block_type = load_be32(image_ + 4);
        sb.header_sequence = load_be32(image_ + 8);

        if (sb.magic != kJbd2MagicNumber) {
            return fail_bool(Error::BadSuperblockMagic,
                             "bad journal superblock magic 0x" +
                                 to_hex(sb.magic) +
                             " (expected 0xC03B3998)",
                             0, 0);
        }
        if (sb.block_type != kBlockSuperblockV1 &&
            sb.block_type != kBlockSuperblockV2) {
            return fail_bool(Error::BadSuperblockType,
                             "superblock h_blocktype must be 3 (v1) or 4 (v2), "
                             "got " +
                                 std::to_string(sb.block_type),
                             0, 4);
        }

        sb.blocksize = load_be32(image_ + kSbOffBlocksize);
        sb.maxlen = load_be32(image_ + kSbOffMaxlen);
        std::memcpy(sb.uuid.data(), image_ + kSbOffUuid, kUuidSize);
        sb.feature_compat = load_be32(image_ + kSbOffFeatureCompat);
        sb.feature_incompat = load_be32(image_ + kSbOffFeatureIncompat);
        sb.feature_ro_compat = load_be32(image_ + kSbOffFeatureRoCompat);
        sb.head = load_be32(image_ + kSbOffHead);
        sb.tail = load_be32(image_ + kSbOffTail);
        sb.first = load_be32(image_ + kSbOffFirst);
        sb.sequence = load_be32(image_ + kSbOffSequence);
        sb.start = load_be32(image_ + kSbOffStart);
        sb.errno_value = load_be32(image_ + kSbOffErrno);
        sb.checksum_type = image_[kSbOffChecksumType];
        sb.stored_superblock_checksum = load_be32(image_ + kSbOffChecksum);

        blocksize_ = sb.blocksize;
        first_ = sb.first;
        maxlen_ = sb.maxlen;

        if (sb.blocksize < kMinBlocksize || sb.blocksize > kMaxBlocksize ||
            !is_power_of_two(sb.blocksize)) {
            return fail_bool(
                Error::BadBlockSize,
                "s_blocksize must be a power of two in [1024, 65536], got " +
                    std::to_string(sb.blocksize),
                0, kSbOffBlocksize);
        }
        if (sb.maxlen == 0u) {
            return fail_bool(Error::BadMaxLen, "s_maxlen must be non-zero", 0,
                             kSbOffMaxlen);
        }
        if (sb.first >= sb.maxlen) {
            return fail_bool(Error::BadFirst,
                             "s_first (" + std::to_string(sb.first) +
                                 ") must be < s_maxlen (" +
                                 std::to_string(sb.maxlen) + ")",
                             0, kSbOffFirst);
        }
        if (sb.start < sb.first || sb.start >= sb.maxlen) {
            return fail_bool(Error::BadStart,
                             "s_start (" + std::to_string(sb.start) +
                                 ") outside ring [s_first, s_maxlen) = [" +
                                 std::to_string(sb.first) + "," +
                                 std::to_string(sb.maxlen) + ")",
                             0, kSbOffStart);
        }

        const uint32_t incompat = sb.feature_incompat;
        if ((incompat & kFeatureIncompatCsumV2) != 0u &&
            (incompat & kFeatureIncompatCsumV3) != 0u) {
            return fail_bool(Error::BadFeatures,
                             "CSUM_V2 and CSUM_V3 are mutually exclusive "
                             "checksum formats (s_feature_incompat=0x" +
                                 to_hex(incompat) + ")",
                             0, kSbOffFeatureIncompat);
        }
        if ((incompat & kFeatureIncompatCsumV2) != 0u) {
            return fail_bool(Error::BadFeatures,
                             "CSUM_V2 journal checksums are not supported by "
                             "this verifier (s_feature_incompat=0x" +
                                 to_hex(incompat) + ")",
                             0, kSbOffFeatureIncompat);
        }
        if ((incompat & kFeatureIncompatCsumV3) == 0u) {
            return fail_bool(Error::BadFeatures,
                             "verifier requires JBD2_FEATURE_INCOMPAT_CSUM_V3 "
                             "(0x10) (s_feature_incompat=0x" +
                                 to_hex(incompat) + ")",
                             0, kSbOffFeatureIncompat);
        }
        if ((incompat & kFeatureIncompat64Bit) == 0u) {
            return fail_bool(Error::BadFeatures,
                             "verifier requires JBD2_FEATURE_INCOMPAT_64BIT "
                             "(0x2) (s_feature_incompat=0x" +
                                 to_hex(incompat) + ")",
                             0, kSbOffFeatureIncompat);
        }
        if ((incompat & kFeatureIncompatFastCommit) != 0u) {
            return fail_bool(Error::BadFeatures,
                             "fast-commit journal blocks are not supported "
                             "by this verifier (s_feature_incompat=0x" +
                                 to_hex(incompat) + ")",
                             0, kSbOffFeatureIncompat);
        }
        constexpr uint32_t kKnownIncompat =
            kFeatureIncompatRevoke | kFeatureIncompat64Bit |
            kFeatureIncompatAsyncCommit | kFeatureIncompatCsumV3;
        if ((incompat & ~kKnownIncompat) != 0u) {
            return fail_bool(Error::BadFeatures,
                             "unknown/unsupported s_feature_incompat bits 0x" +
                                 to_hex(incompat & ~kKnownIncompat) +
                                 " in s_feature_incompat=0x" +
                                 to_hex(incompat),
                             0, kSbOffFeatureIncompat);
        }
        if (sb.checksum_type != kChecksumTypeCrc32c) {
            return fail_bool(Error::BadChecksumType,
                             "CSUM_V3 journal requires s_checksum_type=4 "
                             "(CRC32C), got " +
                                 std::to_string(static_cast<unsigned>(
                                     sb.checksum_type)),
                             0, kSbOffChecksumType);
        }

        // Superblock CRC32C: raw register convention, seed ~0, coverage ends
        // at the first s_chksum word which is zeroed during calculation.
        uint8_t zero_checksum[4] = {0, 0, 0, 0};
        uint32_t computed =
            crc32c_update_raw(kJbd2InitialCrc, image_, kSbOffChecksum);
        computed = crc32c_update_raw(computed, zero_checksum,
                                    sizeof(zero_checksum));
        sb.computed_superblock_checksum = computed;
        uint8_t computed_be[4];
        store_be32(computed_be, computed);
        if (!constant_time_equal_bytes(computed_be,
                                        image_ + kSbOffChecksum, 4)) {
            return fail_bool(
                Error::SuperblockChecksum,
                "journal superblock CRC32C mismatch: stored 0x" +
                    to_hex(sb.stored_superblock_checksum) + " computed 0x" +
                    to_hex(computed),
                0, kSbOffChecksum);
        }

        // UUID-seeded raw CRC state used by every tag/commit checksum.
        csum_seed_ = crc32c_update_raw(kJbd2InitialCrc, sb.uuid.data(),
                                       kUuidSize);

        if (policy_.fs_total_blocks == 0u) {
            report_.warnings.push_back(
                "AuditPolicy::fs_total_blocks is 0; target block boundary "
                "check is skipped");
        }
        if (policy_.journal_ranges.empty()) {
            report_.warnings.push_back(
                "AuditPolicy::journal_ranges is empty; journal self-overwrite "
                "check is skipped");
        }
        return true;
    }

    static std::string to_hex(uint32_t value) {
        static const char digits[] = "0123456789ABCDEF";
        std::string out(8, '0');
        for (int i = 0; i < 8; ++i) {
            out[static_cast<std::size_t>(7 - i)] =
                digits[(value >> (4 * i)) & 0xFu];
        }
        return out;
    }

    bool scan_transactions() {
        uint64_t position = static_cast<uint64_t>(report_.superblock.start);
        const uint64_t ring_blocks =
            static_cast<uint64_t>(maxlen_) - static_cast<uint64_t>(first_);
        uint64_t steps = 0;
        uint32_t previous_sequence = 0;
        bool have_previous = false;

        while (steps < ring_blocks) {
            const uint8_t* header = nullptr;
            if (!block_pointer(position, header)) {
                return fail_bool(Error::ShortBlockRead,
                                 "scan block " + std::to_string(position) +
                                     " is outside the image buffer",
                                 position, 0);
            }

            const uint32_t magic = load_be32(header);
            if (magic != kJbd2MagicNumber) {
                // Zeroed/free ring space marks the natural end of the
                // contiguous committed log.  Any non-zero block with a bad
                // magic at a transaction boundary is corruption/attack and
                // must fail closed instead of being silently skipped.
                if (block_all_zero(header, static_cast<std::size_t>(blocksize_))) {
                    break;
                }
                return fail_bool(Error::BadHeaderMagic,
                                 "non-journal block (bad magic) at expected "
                                 "DESCRIPTOR position ring block " +
                                     std::to_string(position),
                                 position, 0);
            }
            const uint32_t type = load_be32(header + 4);
            if (type != kBlockDescriptor) {
                return fail_bool(
                    Error::BadHeaderType,
                    "expected JBD2_DESCRIPTOR_BLOCK (1) at scan position " +
                        std::to_string(position) + ", found block type " +
                        std::to_string(type),
                    position, 4);
            }

            TransactionInfo transaction;
            uint64_t consumed = 0;
            if (!parse_transaction(position, header, transaction, consumed)) {
                return false;
            }

            if (have_previous && transaction.sequence <= previous_sequence) {
                return fail_bool(
                    Error::BadHeaderSequence,
                    "transaction sequence " +
                        std::to_string(transaction.sequence) +
                        " is not strictly greater than previous sequence " +
                        std::to_string(previous_sequence),
                    position, 8);
            }
            previous_sequence = transaction.sequence;
            have_previous = true;

            report_.transactions.push_back(std::move(transaction));
            report_.has_complete_transaction = true;
            steps += consumed;
            position = ring_advance(position, consumed);
        }

        report_.ring_blocks_scanned = steps;

        if (!report_.has_complete_transaction) {
            return fail_bool(Error::NoCompleteTransaction,
                             "no complete committed JBD2 transaction found "
                             "from s_start=" +
                                 std::to_string(report_.superblock.start));
        }
        return true;
    }

    bool parse_transaction(uint64_t descriptor_index,
                           const uint8_t* descriptor,
                           TransactionInfo& transaction,
                           uint64_t& consumed) {
        transaction.sequence = load_be32(descriptor + 8);
        transaction.descriptor_block =
            static_cast<uint32_t>(descriptor_index);

        // ---- Tags inside the descriptor block ---------------------------
        std::size_t tag_offset = kJournalHeaderSize;
        uint32_t tag_index = 0;
        bool last_tag_seen = false;

        while (true) {
            if (tag_offset + kTag3Size > static_cast<std::size_t>(blocksize_)) {
                return fail_bool(Error::BadTag,
                                 "journal_block_tag3_t overruns descriptor "
                                 "block " +
                                     std::to_string(descriptor_index),
                                 descriptor_index, tag_offset);
            }
            const uint8_t* tag = descriptor + tag_offset;

            TagInfo tag_info;
            tag_info.descriptor_block =
                static_cast<uint32_t>(descriptor_index);
            tag_info.tag_index = tag_index;
            tag_info.target_block =
                static_cast<uint64_t>(load_be32(tag)) |
                (static_cast<uint64_t>(load_be32(tag + 8)) << 32);
            tag_info.flags = load_be32(tag + 4);
            tag_info.stored_checksum = load_be32(tag + 12);

            if ((tag_info.flags & ~kKnownTagFlags) != 0u) {
                return fail_bool(
                    Error::BadTag,
                    "unknown tag flag bits 0x" +
                        to_hex(tag_info.flags & ~kKnownTagFlags),
                    descriptor_index, tag_offset + 4);
            }
            tag_info.same_uuid =
                (tag_info.flags & kTagFlagSameUuid) != 0u;
            tag_info.escaped = (tag_info.flags & kTagFlagEscape) != 0u;
            tag_info.last_tag = (tag_info.flags & kTagFlagLastTag) != 0u;

            // Tag `tag_index` describes data block descriptor+1+tag_index in
            // ring order (cyclic across s_maxlen -> s_first).
            const uint64_t data_index =
                ring_advance(descriptor_index, 1u + tag_index);
            const uint8_t* data_block = nullptr;
            if (!block_pointer(data_index, data_block)) {
                return fail_bool(Error::ShortBlockRead,
                                 "data block for tag " +
                                     std::to_string(tag_index) +
                                     " (ring block " +
                                     std::to_string(data_index) +
                                     ") is outside the image buffer",
                                 data_index, 0);
            }
            tag_info.data_block = static_cast<uint32_t>(data_index);

            // tag3 t_checksum = CRC32C_raw(seed, BE32(h_sequence)) then
            // continued over the full stored data block (escaped form).
            uint32_t checksum = crc32c_update_raw(
                csum_seed_, descriptor + 8, sizeof(uint32_t));
            checksum = crc32c_update_raw(
                checksum, data_block, static_cast<std::size_t>(blocksize_));
            tag_info.computed_checksum = checksum;

            if (!constant_time_equal_u32(checksum,
                                         tag_info.stored_checksum)) {
                return fail_bool(
                    Error::TagChecksum,
                    "tag " + std::to_string(tag_index) + " (target block " +
                        std::to_string(tag_info.target_block) +
                        ") CRC32C mismatch: stored 0x" +
                        to_hex(tag_info.stored_checksum) + " computed 0x" +
                        to_hex(checksum),
                    descriptor_index, tag_offset + 12);
            }

            transaction.tags.push_back(tag_info);
            ++tag_index;
            tag_offset += kTag3Size;

            if (!tag_info.same_uuid) {
                if (tag_offset + kUuidSize >
                    static_cast<std::size_t>(blocksize_)) {
                    return fail_bool(Error::BadTag,
                                     "per-tag UUID overruns descriptor block " +
                                         std::to_string(descriptor_index),
                                     descriptor_index, tag_offset);
                }
                std::memcpy(transaction.tags.back().inline_uuid.data(),
                            descriptor + tag_offset, kUuidSize);
                tag_offset += kUuidSize;
            }

            if (tag_info.last_tag) {
                last_tag_seen = true;
                break;
            }
        }

        if (!last_tag_seen) {
            return fail_bool(Error::BadTag,
                             "descriptor block " +
                                 std::to_string(descriptor_index) +
                                 " has no JBD2_FLAG_LAST_TAG",
                             descriptor_index, tag_offset);
        }

        const uint64_t after_data =
            ring_advance(descriptor_index, 1u + transaction.tags.size());
        consumed = 1u + static_cast<uint64_t>(transaction.tags.size());

        // ---- Optional revoke block --------------------------------------
        const uint8_t* next_block = nullptr;
        if (!block_pointer(after_data, next_block)) {
            return fail_bool(Error::ShortBlockRead,
                             "block after transaction data (ring block " +
                                 std::to_string(after_data) +
                                 ") is outside the image buffer",
                             after_data, 0);
        }

        uint64_t commit_index = after_data;
        const uint32_t next_magic = load_be32(next_block);
        const uint32_t next_type = load_be32(next_block + 4);
        const uint32_t next_sequence = load_be32(next_block + 8);

        if (next_magic == kJbd2MagicNumber && next_type == kBlockRevoke) {
            if (next_sequence != transaction.sequence) {
                return fail_bool(
                    Error::BadHeaderSequence,
                    "revoke block sequence " +
                        std::to_string(next_sequence) +
                        " != descriptor/commit sequence " +
                        std::to_string(transaction.sequence),
                    after_data, 8);
            }

            const uint32_t r_count = load_be32(next_block + 12);
            transaction.has_revoke_block = true;
            transaction.revoke_block = static_cast<uint32_t>(after_data);
            transaction.revoke_count_bytes = r_count;

            // Kernel recovery rejects r_count < sizeof(journal_revoke_header_t)
            // or r_count > j_blocksize; either would drive an out-of-bounds
            // record walk.  With INCOMPAT_64BIT records are 8 bytes each.
            if (r_count < kRevokeHeaderSize || r_count > blocksize_) {
                return fail_bool(
                    Error::BadRevokeCount,
                    "revoke block " + std::to_string(after_data) +
                        " r_count=" + std::to_string(r_count) +
                        " outside [16, s_blocksize=" +
                        std::to_string(blocksize_) + "]",
                    after_data, 12);
            }
            const uint32_t record_bytes = r_count - kRevokeHeaderSize;
            if ((record_bytes % 8u) != 0u) {
                return fail_bool(
                    Error::BadRevokeCount,
                    "revoke block " + std::to_string(after_data) +
                        " r_count=" + std::to_string(r_count) +
                        " is not 16 + 8*N (64BIT records)",
                    after_data, 12);
            }

            std::size_t record_offset = kRevokeHeaderSize;
            while (record_offset < static_cast<std::size_t>(r_count)) {
                const uint64_t revoked = load_be64(next_block + record_offset);
                transaction.revokes.push_back(
                    RevokeInfo{revoked, transaction.sequence});
                record_offset += 8u;
            }

            consumed += 1u;
            commit_index = ring_next(after_data);
        }

        // ---- Commit block ------------------------------------------------
        const uint8_t* commit_block = nullptr;
        if (!block_pointer(commit_index, commit_block)) {
            return fail_bool(Error::ShortBlockRead,
                             "commit block (ring block " +
                                 std::to_string(commit_index) +
                                 ") is outside the image buffer",
                             commit_index, 0);
        }
        if (load_be32(commit_block) != kJbd2MagicNumber) {
            return fail_bool(Error::BadHeaderMagic,
                             "commit block at ring index " +
                                 std::to_string(commit_index) +
                                 " has bad magic",
                             commit_index, 0);
        }
        if (load_be32(commit_block + 4) != kBlockCommit) {
            return fail_bool(Error::BadTransactionLayout,
                             "expected JBD2_COMMIT_BLOCK (2) at ring index " +
                                 std::to_string(commit_index) +
                                 ", found type " +
                                 std::to_string(load_be32(commit_block + 4)),
                             commit_index, 4);
        }
        if (load_be32(commit_block + 8) != transaction.sequence) {
            return fail_bool(
                Error::BadHeaderSequence,
                "commit sequence " +
                    std::to_string(load_be32(commit_block + 8)) +
                    " != transaction sequence " +
                    std::to_string(transaction.sequence),
                commit_index, 8);
        }
        transaction.commit_block = static_cast<uint32_t>(commit_index);

        const uint32_t stored_commit_checksum =
            load_be32(commit_block + kCommitBlockChecksumOffset);
        uint32_t commit_checksum =
            crc32c_update_raw(csum_seed_, commit_block,
                              kCommitBlockChecksumOffset);
        const uint8_t zero_word[4] = {0, 0, 0, 0};
        commit_checksum = crc32c_update_raw(commit_checksum, zero_word,
                                           sizeof(zero_word));
        commit_checksum = crc32c_update_raw(
            commit_checksum,
            commit_block + kCommitBlockChecksumOffset + 4,
            static_cast<std::size_t>(blocksize_) -
                kCommitBlockChecksumOffset - 4u);

        if (!constant_time_equal_u32(commit_checksum,
                                    stored_commit_checksum)) {
            return fail_bool(
                Error::CommitChecksum,
                "commit block " + std::to_string(commit_index) +
                    " CRC32C mismatch: stored 0x" +
                    to_hex(stored_commit_checksum) + " computed 0x" +
                    to_hex(commit_checksum),
                commit_index, kCommitBlockChecksumOffset);
        }

        consumed += 1u;
        return true;
    }

    bool is_protected(uint64_t block) const {
        if (policy_.protect_boot_block && BlockRange{0, 1}.contains(block)) {
            return true;
        }
        for (const BlockRange& range : auto_protected_ranges_) {
            if (range.contains(block)) {
                return true;
            }
        }
        for (const BlockRange& range : policy_.protected_ranges) {
            if (range.contains(block)) {
                return true;
            }
        }
        return false;
    }

    bool is_journal_block(uint64_t block) const {
        for (const BlockRange& range : policy_.journal_ranges) {
            if (range.contains(block)) {
                return true;
            }
        }
        return false;
    }

    const RevokeInfo* find_later_revoke(uint64_t target,
                                       uint32_t transaction_sequence) const {
        for (const TransactionInfo& transaction : report_.transactions) {
            for (const RevokeInfo& revoke : transaction.revokes) {
                if (revoke.revoked_block == target &&
                    revoke.revoke_sequence > transaction_sequence) {
                    return &revoke;
                }
            }
        }
        return nullptr;
    }

    bool audit_targets() {
        for (const TransactionInfo& transaction : report_.transactions) {
            for (const TagInfo& tag : transaction.tags) {
                const uint64_t target = tag.target_block;
                const RevokeInfo* suppression =
                    find_later_revoke(target, transaction.sequence);
                if (suppression != nullptr) {
                    report_.suppressed_targets.push_back(SuppressedTarget{
                        target, transaction.sequence,
                        suppression->revoke_sequence});
                    continue;
                }

                if (policy_.fs_total_blocks != 0u &&
                    target >= policy_.fs_total_blocks) {
                    return fail_bool(
                        Error::TargetOutOfFilesystem,
                        "replay target block " + std::to_string(target) +
                            " (transaction " +
                            std::to_string(transaction.sequence) + ") is "
                            "outside filesystem total blocks " +
                            std::to_string(policy_.fs_total_blocks),
                        tag.descriptor_block, 0);
                }
                if (is_journal_block(target)) {
                    return fail_bool(
                        Error::TargetJournalSelf,
                        "replay target block " + std::to_string(target) +
                            " (transaction " +
                            std::to_string(transaction.sequence) +
                            ") lies inside the journal's own physical extent; "
                            "replaying it would overwrite the log",
                        tag.descriptor_block, 0);
                }
                if (is_protected(target)) {
                    return fail_bool(
                        Error::TargetProtectedRange,
                        "replay target block " + std::to_string(target) +
                            " (transaction " +
                            std::to_string(transaction.sequence) +
                            ") hits a read-only protected range (boot "
                            "sector/superblock copy)",
                        tag.descriptor_block, 0);
                }

                report_.accepted_targets.push_back(AuditedTarget{
                    target, transaction.sequence, tag.tag_index,
                    tag.escaped});
            }
        }
        return true;
    }
};

} // namespace

const char* error_string(Error error) noexcept {
    switch (error) {
    case Error::Ok: return "ok";
    case Error::NullBuffer: return "null image buffer";
    case Error::TruncatedImage: return "image truncated";
    case Error::BadSuperblockMagic: return "bad journal superblock magic";
    case Error::BadSuperblockType: return "bad journal superblock type";
    case Error::BadBlockSize: return "invalid s_blocksize";
    case Error::BadMaxLen: return "invalid s_maxlen";
    case Error::BadFirst: return "invalid s_first";
    case Error::BadStart: return "invalid s_start";
    case Error::BadFeatures: return "illegal or unsupported feature flags";
    case Error::BadChecksumType: return "unsupported checksum type";
    case Error::SuperblockChecksum: return "superblock CRC32C mismatch";
    case Error::ShortBlockRead: return "block read exceeds image";
    case Error::BadHeaderMagic: return "bad journal block header magic";
    case Error::BadHeaderType: return "unexpected journal block type";
    case Error::BadHeaderSequence: return "invalid transaction sequence";
    case Error::BadTag: return "malformed block tag";
    case Error::TagChecksum: return "tag3 CRC32C mismatch";
    case Error::CommitChecksum: return "commit block CRC32C mismatch";
    case Error::BadRevokeCount: return "malformed revoke r_count";
    case Error::BadTransactionLayout: return "invalid transaction layout";
    case Error::TargetOutOfFilesystem: return "target block outside filesystem";
    case Error::TargetProtectedRange: return "target hits protected range";
    case Error::TargetJournalSelf: return "target overwrites journal itself";
    case Error::NoCompleteTransaction: return "no complete transaction";
    case Error::InvalidPolicy: return "invalid audit policy";
    case Error::InternalError: return "internal verifier error";
    }
    return "unknown error";
}

Report verify_jbd2_image(const uint8_t* image, std::size_t image_size,
                        const AuditPolicy& policy) {
    try {
        Scanner scanner(image, image_size, policy);
        return scanner.run();
    } catch (const std::exception& ex) {
        Report report;
        report.error = Error::InternalError;
        report.error_message = std::string("verifier exception: ") + ex.what();
        return report;
    } catch (...) {
        Report report;
        report.error = Error::InternalError;
        report.error_message = "verifier unknown exception";
        return report;
    }
}

Report verify_jbd2_image(const std::vector<uint8_t>& image,
                        const AuditPolicy& policy) {
    if (image.empty()) {
        return verify_jbd2_image(static_cast<const uint8_t*>(nullptr), 0,
                                 policy);
    }
    return verify_jbd2_image(image.data(), image.size(), policy);
}

void restore_escaped_magic(uint8_t* block, std::size_t block_size) noexcept {
    if (block == nullptr || block_size < 4u) {
        return;
    }
    block[0] = static_cast<uint8_t>((kJbd2MagicNumber >> 24) & 0xFFu);
    block[1] = static_cast<uint8_t>((kJbd2MagicNumber >> 16) & 0xFFu);
    block[2] = static_cast<uint8_t>((kJbd2MagicNumber >> 8) & 0xFFu);
    block[3] = static_cast<uint8_t>(kJbd2MagicNumber & 0xFFu);
}

std::vector<BlockRange> default_ext4_protected_ranges(
    uint32_t fs_block_size, uint32_t blocks_per_group,
    uint64_t fs_total_blocks) {
    std::vector<BlockRange> ranges;
    if (fs_block_size == 0u || blocks_per_group == 0u ||
        fs_total_blocks == 0u) {
        return ranges;
    }

    // The primary ext4 superblock lives at byte offset 1024.
    const uint64_t superblock_byte_offset = 1024ULL;
    const uint64_t sb_block_in_group =
        superblock_byte_offset / static_cast<uint64_t>(fs_block_size);

    auto add_range = [&](uint64_t begin, uint64_t end) {
        if (begin >= fs_total_blocks) {
            return;
        }
        end = std::min(end, fs_total_blocks);
        if (end > begin) {
            ranges.push_back(BlockRange{begin, end});
        }
    };

    // Boot sector / primary superblock region in group 0.
    add_range(0, sb_block_in_group + 1u);

    const uint64_t total_groups =
        (fs_total_blocks + static_cast<uint64_t>(blocks_per_group) - 1ULL) /
        static_cast<uint64_t>(blocks_per_group);

    auto group_has_backup_superblock = [](uint64_t group) {
        if (group == 0u || group == 1u) {
            return true;
        }
        for (uint64_t base = 3u; base <= 7u; base += 2u) {
            uint64_t power = base;
            while (power <= group) {
                if (power == group) {
                    return true;
                }
                if (power > group / base) {
                    break;
                }
                power *= base;
            }
        }
        return false;
    };

    for (uint64_t group = 1; group < total_groups; ++group) {
        if (!group_has_backup_superblock(group)) {
            continue;
        }
        const uint64_t group_first_block =
            group * static_cast<uint64_t>(blocks_per_group);
        const uint64_t sb_block = group_first_block + sb_block_in_group;
        add_range(sb_block, sb_block + 1u);
    }

    std::sort(ranges.begin(), ranges.end(),
              [](const BlockRange& a, const BlockRange& b) {
                  return a.begin_block < b.begin_block;
              });
    ranges.erase(std::unique(ranges.begin(), ranges.end(),
                             [](const BlockRange& a, const BlockRange& b) {
                                 return a.begin_block == b.begin_block &&
                                        a.end_block == b.end_block;
                             }),
                 ranges.end());
    return ranges;
}

} // namespace jbd2
