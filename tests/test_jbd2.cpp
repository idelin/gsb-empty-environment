// SPDX-License-Identifier: MIT
//
// Self-contained unit tests for the zero-dependency JBD2 verifier.  No
// external test framework is used.  The fixture builder emits genuine
// big-endian JBD2 CSUM_V3/64BIT images using the same on-disk checksum
// construction as the Linux kernel (UUID-seeded raw CRC32C chaining).
#include "jbd2/crc32c.hpp"
#include "jbd2/jbd2.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Minimal test harness
// ---------------------------------------------------------------------------

struct TestFailure : std::runtime_error {
    explicit TestFailure(const std::string& message)
        : std::runtime_error(message) {}
};

int g_check_count = 0;
int g_failure_count = 0;

#define JBD2_CHECK(condition)                                                \
    do {                                                                     \
        ++g_check_count;                                                     \
        if (!(condition)) {                                                  \
            throw TestFailure(std::string(__FILE__) + ":" +                 \
                              std::to_string(__LINE__) +                    \
                              ": CHECK failed: " #condition);               \
        }                                                                    \
    } while (0)

#define JBD2_CHECK_EQ(actual, expected)                                      \
    do {                                                                     \
        ++g_check_count;                                                     \
        auto jbd2_actual_ = (actual);                                        \
        auto jbd2_expected_ = (expected);                                    \
        if (!(jbd2_actual_ == jbd2_expected_)) {                             \
            throw TestFailure(std::string(__FILE__) + ":" +                 \
                              std::to_string(__LINE__) +                    \
                              ": CHECK_EQ failed: " #actual " == " #expected); \
        }                                                                    \
    } while (0)

struct TestCase {
    std::string name;
    std::function<void()> function;
};

std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        test_registry().push_back(TestCase{name, function});
    }
};

#define JBD2_TEST(name)                                                      \
    static void test_##name();                                               \
    static TestRegistrar registrar_##name("" #name, test_##name);           \
    static void test_##name()

// ---------------------------------------------------------------------------
// Big-endian helpers / deterministic patterns
// ---------------------------------------------------------------------------

void put_be32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(value & 0xFFu);
}

void put_be64(uint8_t* p, uint64_t value) {
    put_be32(p, static_cast<uint32_t>((value >> 32) & 0xFFFFFFFFu));
    put_be32(p + 4, static_cast<uint32_t>(value & 0xFFFFFFFFu));
}

uint32_t get_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

std::vector<uint8_t> pattern_block(uint32_t blocksize, uint8_t seed) {
    std::vector<uint8_t> block(blocksize);
    for (uint32_t i = 0; i < blocksize; ++i) {
        block[i] = static_cast<uint8_t>((static_cast<uint32_t>(seed) * 31u +
                                         i * 7u + (i >> 3)) &
                                        0xFFu);
    }
    return block;
}

std::vector<uint8_t> magic_prefix_block(uint32_t blocksize, uint8_t seed) {
    std::vector<uint8_t> block = pattern_block(blocksize, seed);
    put_be32(block.data(), jbd2::kJbd2MagicNumber);
    return block;
}

// ---------------------------------------------------------------------------
// Faithful JBD2 image builder
// ---------------------------------------------------------------------------

struct TagSpec {
    uint64_t target_block = 0;
    std::vector<uint8_t> data;
    bool same_uuid = true;
    std::array<uint8_t, 16> inline_uuid{};
};

struct LaidTransaction {
    uint32_t sequence = 0;
    uint32_t descriptor_block = 0;
    std::vector<uint32_t> data_blocks;
    bool has_revoke = false;
    uint32_t revoke_block = 0;
    uint32_t commit_block = 0;
};

class JournalImageBuilder {
public:
    uint32_t blocksize = 1024;
    uint32_t maxlen = 128;
    uint32_t first = 1;
    uint32_t start = 1;
    uint32_t feature_incompat =
        jbd2::kFeatureIncompatRevoke | jbd2::kFeatureIncompat64Bit |
        jbd2::kFeatureIncompatCsumV3;
    uint8_t checksum_type = jbd2::kChecksumTypeCrc32c;
    std::array<uint8_t, 16> uuid{
        0x5A, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F, 0x60, 0x61,
        0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69};

    std::vector<uint8_t> image;
    std::vector<LaidTransaction> layout;

    JournalImageBuilder() { reset(); }

    explicit JournalImageBuilder(uint32_t blocksize_value,
                                uint32_t maxlen_value,
                                uint32_t start_value = 1)
        : blocksize(blocksize_value), maxlen(maxlen_value),
          start(start_value) {
        first = 1;
        reset();
    }

    void reset() {
        image.assign(static_cast<std::size_t>(maxlen) * blocksize, 0);
        layout.clear();
        cursor_ = static_cast<uint64_t>(start);
        write_superblock();
    }

    uint32_t crc_seed() const {
        return jbd2::crc32c_update_raw(0xFFFFFFFFu, uuid.data(),
                                       uuid.size());
    }

    uint64_t ring_next(uint64_t index) const {
        return index + 1u >= static_cast<uint64_t>(maxlen)
                   ? static_cast<uint64_t>(first)
                   : index + 1u;
    }

    uint64_t ring_advance(uint64_t index, uint64_t steps) const {
        uint64_t current = index;
        for (uint64_t i = 0; i < steps; ++i) {
            current = ring_next(current);
        }
        return current;
    }

    uint8_t* block_ptr(uint64_t index) {
        return image.data() +
               static_cast<std::size_t>(index) * blocksize;
    }

    void write_header(uint8_t* block, uint32_t type, uint32_t sequence) {
        put_be32(block, jbd2::kJbd2MagicNumber);
        put_be32(block + 4, type);
        put_be32(block + 8, sequence);
    }

    void write_superblock() {
        uint8_t* sb = image.data();
        std::memset(sb, 0, jbd2::kSuperblockSize);
        write_header(sb, jbd2::kBlockSuperblockV2, 0);
        put_be32(sb + 0x0C, blocksize);
        put_be32(sb + 0x10, maxlen);
        std::memcpy(sb + 0x14, uuid.data(), uuid.size());
        put_be32(sb + 0xEC, 0); // feature_compat
        put_be32(sb + 0xF0, feature_incompat);
        put_be32(sb + 0xF4, 0); // feature_ro_compat
        put_be32(sb + 0xF8, 0); // s_head
        put_be32(sb + 0xFC, 0); // s_tail
        put_be32(sb + 0x100, first);
        put_be32(sb + 0x104, 0); // s_sequence, finalized later
        put_be32(sb + 0x108, start);
        put_be32(sb + 0x10C, 0); // s_errno
        sb[0x110] = checksum_type;
        put_be32(sb + 0x114, 0);
    }

    void finalize_superblock(uint32_t highest_sequence) {
        uint8_t* sb = image.data();
        put_be32(sb + 0x104, highest_sequence);
        std::memset(sb + 0x114, 0, 4);
        uint32_t checksum =
            jbd2::crc32c_update_raw(0xFFFFFFFFu, sb, 0x114);
        const uint8_t zero_word[4] = {0, 0, 0, 0};
        checksum = jbd2::crc32c_update_raw(checksum, zero_word, 4);
        put_be32(sb + 0x114, checksum);
    }

    LaidTransaction add_transaction(
        uint32_t sequence, const std::vector<TagSpec>& tags,
        const std::vector<uint64_t>& revoke_blocks = {},
        uint32_t revoke_count_override = 0,
        bool emit_revoke_block = true) {
        LaidTransaction laid;
        laid.sequence = sequence;
        laid.descriptor_block = static_cast<uint32_t>(cursor_);

        uint8_t* descriptor = block_ptr(cursor_);
        std::memset(descriptor, 0, blocksize);
        write_header(descriptor, jbd2::kBlockDescriptor, sequence);

        const uint32_t seed = crc_seed();
        std::size_t tag_offset = jbd2::kJournalHeaderSize;

        for (std::size_t i = 0; i < tags.size(); ++i) {
            const TagSpec& tag = tags[i];
            const uint64_t data_index =
                ring_advance(cursor_, 1u + static_cast<uint64_t>(i));
            uint8_t* data_block = block_ptr(data_index);
            std::memset(data_block, 0, blocksize);
            const std::size_t copy_length =
                std::min<std::size_t>(tag.data.size(), blocksize);
            if (copy_length != 0u) {
                std::memcpy(data_block, tag.data.data(), copy_length);
            }

            bool escaped = false;
            if (get_be32(data_block) == jbd2::kJbd2MagicNumber) {
                // JBD2 escape: the magic prefix is zeroed in the journal.
                data_block[0] = 0;
                data_block[1] = 0;
                data_block[2] = 0;
                data_block[3] = 0;
                escaped = true;
            }

            uint32_t checksum = jbd2::crc32c_update_raw(
                seed, descriptor + 8, sizeof(uint32_t));
            checksum = jbd2::crc32c_update_raw(checksum, data_block,
                                               blocksize);

            uint32_t flags = 0;
            if (tag.same_uuid) {
                flags |= jbd2::kTagFlagSameUuid;
            }
            if (escaped) {
                flags |= jbd2::kTagFlagEscape;
            }
            if (i + 1u == tags.size()) {
                flags |= jbd2::kTagFlagLastTag;
            }

            uint8_t* tag3 = descriptor + tag_offset;
            put_be32(tag3 + 0,
                     static_cast<uint32_t>(tag.target_block & 0xFFFFFFFFu));
            put_be32(tag3 + 4, flags);
            put_be32(tag3 + 8,
                     static_cast<uint32_t>((tag.target_block >> 32) &
                                           0xFFFFFFFFu));
            put_be32(tag3 + 12, checksum);
            tag_offset += jbd2::kTag3Size;

            if (!tag.same_uuid) {
                std::memcpy(descriptor + tag_offset, tag.inline_uuid.data(),
                           jbd2::kUuidSize);
                tag_offset += jbd2::kUuidSize;
            }

            laid.data_blocks.push_back(static_cast<uint32_t>(data_index));
        }

        uint64_t after_data =
            ring_advance(cursor_, 1u + static_cast<uint64_t>(tags.size()));
        cursor_ = after_data;

        if (emit_revoke_block && !revoke_blocks.empty()) {
            const uint64_t revoke_index = cursor_;
            uint8_t* revoke_block = block_ptr(revoke_index);
            std::memset(revoke_block, 0, blocksize);
            write_header(revoke_block, jbd2::kBlockRevoke, sequence);
            const uint32_t r_count =
                (revoke_count_override != 0u)
                    ? revoke_count_override
                    : static_cast<uint32_t>(
                          jbd2::kRevokeHeaderSize +
                          revoke_blocks.size() * 8u);
            put_be32(revoke_block + 12, r_count);
            for (std::size_t i = 0; i < revoke_blocks.size(); ++i) {
                put_be64(revoke_block + jbd2::kRevokeHeaderSize + i * 8u,
                         revoke_blocks[i]);
            }
            laid.has_revoke = true;
            laid.revoke_block = static_cast<uint32_t>(revoke_index);
            cursor_ = ring_next(revoke_index);
        } else if (revoke_count_override != 0u) {
            // Explicit malformed revoke block even with no records.
            const uint64_t revoke_index = cursor_;
            uint8_t* revoke_block = block_ptr(revoke_index);
            std::memset(revoke_block, 0, blocksize);
            write_header(revoke_block, jbd2::kBlockRevoke, sequence);
            put_be32(revoke_block + 12, revoke_count_override);
            laid.has_revoke = true;
            laid.revoke_block = static_cast<uint32_t>(revoke_index);
            cursor_ = ring_next(revoke_index);
        }

        const uint64_t commit_index = cursor_;
        uint8_t* commit_block = block_ptr(commit_index);
        std::memset(commit_block, 0, blocksize);
        write_header(commit_block, jbd2::kBlockCommit, sequence);

        uint32_t commit_checksum = jbd2::crc32c_update_raw(
            seed, commit_block, jbd2::kCommitBlockChecksumOffset);
        const uint8_t zero_word[4] = {0, 0, 0, 0};
        commit_checksum =
            jbd2::crc32c_update_raw(commit_checksum, zero_word, 4);
        commit_checksum = jbd2::crc32c_update_raw(
            commit_checksum,
            commit_block + jbd2::kCommitBlockChecksumOffset + 4,
            blocksize - jbd2::kCommitBlockChecksumOffset - 4u);
        put_be32(commit_block + jbd2::kCommitBlockChecksumOffset,
                 commit_checksum);

        laid.commit_block = static_cast<uint32_t>(commit_index);
        cursor_ = ring_next(commit_index);

        layout.push_back(laid);
        return laid;
    }

    void write_to_file(const std::string& path) const {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        JBD2_CHECK(out.good());
        out.write(reinterpret_cast<const char*>(image.data()),
                  static_cast<std::streamsize>(image.size()));
        JBD2_CHECK(out.good());
    }

private:
    uint64_t cursor_ = 1;
};

// ---------------------------------------------------------------------------
// Shared canonical scenario: 3 transactions, revoke suppression and escape.
// ---------------------------------------------------------------------------

struct CanonicalFixture {
    JournalImageBuilder builder;
    jbd2::AuditPolicy policy;
    std::vector<uint8_t> escaped_original;
};

CanonicalFixture build_canonical_fixture() {
    CanonicalFixture fixture;
    JournalImageBuilder& builder = fixture.builder;

    TagSpec escaped_tag;
    escaped_tag.target_block = 1001;
    escaped_tag.data = magic_prefix_block(builder.blocksize, 0x11);
    fixture.escaped_original = escaped_tag.data;

    TagSpec uuid_tag;
    uuid_tag.target_block = 1002;
    uuid_tag.data = pattern_block(builder.blocksize, 0x22);
    uuid_tag.same_uuid = false;
    uuid_tag.inline_uuid = builder.uuid;

    builder.add_transaction(
        10,
        {TagSpec{1000, pattern_block(builder.blocksize, 0x01)},
         escaped_tag, uuid_tag},
        {});

    builder.add_transaction(
        11,
        {TagSpec{2000, pattern_block(builder.blocksize, 0x02)},
         TagSpec{2001, pattern_block(builder.blocksize, 0x03)}},
        {1000, 9999});

    builder.add_transaction(
        12,
        {TagSpec{4000, pattern_block(builder.blocksize, 0x04)}},
        {2001});

    builder.finalize_superblock(12);

    fixture.policy.fs_total_blocks = 1'000'000;
    fixture.policy.protected_ranges.push_back({8192, 8194});
    fixture.policy.journal_ranges.push_back({50000, 50128});
    return fixture;
}

jbd2::Report verify_canonical(const JournalImageBuilder& builder,
                             const jbd2::AuditPolicy& policy) {
    return jbd2::verify_jbd2_image(builder.image, policy);
}

// Build a single-transaction image with one target and optional revoke.
JournalImageBuilder build_single_tx(uint64_t target, uint32_t sequence = 1,
                                    uint32_t blocksize = 1024,
                                    uint32_t maxlen = 64,
                                    const std::vector<uint64_t>& revokes = {},
                                    uint32_t rcount_override = 0) {
    JournalImageBuilder builder(blocksize, maxlen, 1);
    TagSpec tag;
    tag.target_block = target;
    tag.data = pattern_block(blocksize, static_cast<uint8_t>(sequence & 0xFFu));
    builder.add_transaction(sequence, {tag}, revokes, rcount_override);
    builder.finalize_superblock(sequence);
    return builder;
}

// A 1024-byte superblock-only image with controllable fields and valid csum.
std::vector<uint8_t> build_superblock_image(
    uint32_t magic = jbd2::kJbd2MagicNumber,
    uint32_t block_type = jbd2::kBlockSuperblockV2,
    uint32_t blocksize = 1024, uint32_t maxlen = 64, uint32_t first = 1,
    uint32_t start = 1, uint32_t feature_incompat =
        jbd2::kFeatureIncompatRevoke | jbd2::kFeatureIncompat64Bit |
        jbd2::kFeatureIncompatCsumV3,
    uint8_t checksum_type = jbd2::kChecksumTypeCrc32c,
    bool valid_checksum = true) {
    std::vector<uint8_t> sb(jbd2::kSuperblockSize, 0);
    put_be32(sb.data() + 0, magic);
    put_be32(sb.data() + 4, block_type);
    put_be32(sb.data() + 8, 0);
    put_be32(sb.data() + 0x0C, blocksize);
    put_be32(sb.data() + 0x10, maxlen);
    const std::array<uint8_t, 16> uuid = {
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};
    std::memcpy(sb.data() + 0x14, uuid.data(), uuid.size());
    put_be32(sb.data() + 0xEC, 0);
    put_be32(sb.data() + 0xF0, feature_incompat);
    put_be32(sb.data() + 0xF4, 0);
    put_be32(sb.data() + 0xF8, 0);
    put_be32(sb.data() + 0xFC, 0);
    put_be32(sb.data() + 0x100, first);
    put_be32(sb.data() + 0x104, 0);
    put_be32(sb.data() + 0x108, start);
    put_be32(sb.data() + 0x10C, 0);
    sb[0x110] = checksum_type;
    if (valid_checksum) {
        uint32_t checksum =
            jbd2::crc32c_update_raw(0xFFFFFFFFu, sb.data(), 0x114);
        const uint8_t zero_word[4] = {0, 0, 0, 0};
        checksum = jbd2::crc32c_update_raw(checksum, zero_word, 4);
        put_be32(sb.data() + 0x114, checksum);
    }
    return sb;
}

} // namespace

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

JBD2_TEST(crc32c_known_vectors_and_constant_time) {
    const char* message = "123456789";
    JBD2_CHECK_EQ(jbd2::crc32c_castagnoli(
                      reinterpret_cast<const uint8_t*>(message), 9),
                  0xE3069283u);
    JBD2_CHECK_EQ(jbd2::crc32c_castagnoli(nullptr, 0), 0u);

    // Streaming raw chaining must equal the one-shot raw register.
    const uint8_t bytes[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    uint32_t chained = jbd2::crc32c_update_raw(0xFFFFFFFFu, bytes, 3);
    chained = jbd2::crc32c_update_raw(chained, bytes + 3, 3);
    const uint32_t one_shot_raw =
        jbd2::crc32c_update_raw(0xFFFFFFFFu, bytes, 6);
    JBD2_CHECK_EQ(chained, one_shot_raw);
    JBD2_CHECK_EQ(chained ^ 0xFFFFFFFFu,
                  jbd2::crc32c_castagnoli(bytes, 6));

    JBD2_CHECK(jbd2::constant_time_equal_u32(0x12345678u, 0x12345678u));
    JBD2_CHECK(!jbd2::constant_time_equal_u32(0x12345678u, 0x12345679u));
    const uint8_t a[4] = {0xC0, 0x3B, 0x39, 0x98};
    const uint8_t b[4] = {0xC0, 0x3B, 0x39, 0x99};
    JBD2_CHECK(jbd2::constant_time_equal_bytes(a, a, 4));
    JBD2_CHECK(!jbd2::constant_time_equal_bytes(a, b, 4));
}

JBD2_TEST(canonical_multi_transaction_revoke_escape) {
    CanonicalFixture fixture = build_canonical_fixture();
    JournalImageBuilder& builder = fixture.builder;
    jbd2::Report report = verify_canonical(builder, fixture.policy);
    if (!report.ok()) {
        throw TestFailure("canonical fixture rejected: " +
                          report.error_message);
    }

    JBD2_CHECK_EQ(report.transactions.size(), 3u);
    JBD2_CHECK_EQ(report.transactions[0].sequence, 10u);
    JBD2_CHECK_EQ(report.transactions[1].sequence, 11u);
    JBD2_CHECK_EQ(report.transactions[2].sequence, 12u);

    const jbd2::TransactionInfo& tx10 = report.transactions[0];
    JBD2_CHECK_EQ(tx10.tags.size(), 3u);
    JBD2_CHECK(tx10.tags[1].escaped);
    JBD2_CHECK(!tx10.tags[0].escaped);
    JBD2_CHECK(!tx10.tags[2].same_uuid);
    JBD2_CHECK(tx10.tags[2].inline_uuid == builder.uuid);
    JBD2_CHECK(!tx10.tags[0].last_tag && !tx10.tags[1].last_tag &&
               tx10.tags[2].last_tag);

    JBD2_CHECK_EQ(report.suppressed_targets.size(), 2u);
    JBD2_CHECK_EQ(report.suppressed_targets[0].block, 1000u);
    JBD2_CHECK_EQ(report.suppressed_targets[0].transaction_sequence, 10u);
    JBD2_CHECK_EQ(report.suppressed_targets[0].revoke_sequence, 11u);
    JBD2_CHECK_EQ(report.suppressed_targets[1].block, 2001u);
    JBD2_CHECK_EQ(report.suppressed_targets[1].revoke_sequence, 12u);

    JBD2_CHECK_EQ(report.accepted_targets.size(), 4u);
    JBD2_CHECK_EQ(report.accepted_targets[0].block, 1001u);
    JBD2_CHECK(report.accepted_targets[0].escaped);
    JBD2_CHECK_EQ(report.accepted_targets[1].block, 1002u);
    JBD2_CHECK_EQ(report.accepted_targets[2].block, 2000u);
    JBD2_CHECK_EQ(report.accepted_targets[3].block, 4000u);

    // The escaped data slot stores zeroed magic prefix; restoring puts the
    // JBD2 magic back exactly like kernel replay would.
    const uint32_t escaped_data_block = tx10.tags[1].data_block;
    uint8_t* stored = builder.image.data() +
                      static_cast<std::size_t>(escaped_data_block) *
                          builder.blocksize;
    JBD2_CHECK_EQ(get_be32(stored), 0u);
    JBD2_CHECK(std::memcmp(stored + 4, fixture.escaped_original.data() + 4,
                           builder.blocksize - 4) == 0);
    jbd2::restore_escaped_magic(stored, builder.blocksize);
    JBD2_CHECK_EQ(get_be32(stored), jbd2::kJbd2MagicNumber);

    // Revoke blocks were parsed and attached to their transactions.
    JBD2_CHECK(report.transactions[1].has_revoke_block);
    JBD2_CHECK_EQ(report.transactions[1].revokes.size(), 2u);
    JBD2_CHECK_EQ(report.transactions[1].revokes[0].revoked_block, 1000u);
    JBD2_CHECK_EQ(report.transactions[2].revokes[0].revoked_block, 2001u);
}

JBD2_TEST(ring_wrap_scan_from_s_start) {
    JournalImageBuilder builder(1024, 32, 30);
    TagSpec tag100;
    tag100.target_block = 7000;
    tag100.data = pattern_block(1024, 0x10);
    builder.add_transaction(100, {tag100});
    TagSpec tag101;
    tag101.target_block = 7001;
    tag101.data = pattern_block(1024, 0x11);
    builder.add_transaction(101, {tag101});
    builder.finalize_superblock(101);

    jbd2::AuditPolicy policy;
    policy.fs_total_blocks = 1'000'000;
    policy.journal_ranges.push_back({90000, 90032});
    jbd2::Report report = jbd2::verify_jbd2_image(builder.image, policy);
    if (!report.ok()) {
        throw TestFailure("wrap fixture rejected: " + report.error_message);
    }
    JBD2_CHECK_EQ(report.transactions.size(), 2u);
    JBD2_CHECK_EQ(report.transactions[0].descriptor_block, 30u);
    JBD2_CHECK_EQ(report.transactions[0].tags[0].data_block, 31u);
    JBD2_CHECK_EQ(report.transactions[0].commit_block, 1u); // wrapped
    JBD2_CHECK_EQ(report.transactions[1].descriptor_block, 2u);
    JBD2_CHECK_EQ(report.transactions[1].tags[0].data_block, 3u);
    JBD2_CHECK_EQ(report.transactions[1].commit_block, 4u);
    JBD2_CHECK_EQ(report.accepted_targets.size(), 2u);
}

JBD2_TEST(same_sequence_revoke_does_not_suppress) {
    JournalImageBuilder builder = build_single_tx(7777, 7, 1024, 64, {7777});
    jbd2::AuditPolicy policy;
    policy.fs_total_blocks = 1'000'000;
    jbd2::Report report = jbd2::verify_jbd2_image(builder.image, policy);
    if (!report.ok()) {
        throw TestFailure("same-tid revoke fixture rejected: " +
                          report.error_message);
    }
    JBD2_CHECK_EQ(report.suppressed_targets.size(), 0u);
    JBD2_CHECK_EQ(report.accepted_targets.size(), 1u);
    JBD2_CHECK_EQ(report.accepted_targets[0].block, 7777u);
}

JBD2_TEST(superblock_crc_tamper_rejected) {
    const CanonicalFixture fixture = build_canonical_fixture();
    const jbd2::AuditPolicy policy = fixture.policy;

    auto check_tamper = [&](std::size_t offset, uint8_t xor_mask,
                            jbd2::Error expected) {
        std::vector<uint8_t> image = fixture.builder.image;
        image[offset] = static_cast<uint8_t>(image[offset] ^ xor_mask);
        jbd2::Report report = jbd2::verify_jbd2_image(image, policy);
        JBD2_CHECK_EQ(report.error, expected);
    };

    check_tamper(0x14, 0xFFu, jbd2::Error::SuperblockChecksum); // UUID
    check_tamper(0xF8, 0x01u, jbd2::Error::SuperblockChecksum); // s_head
    check_tamper(0x114, 0x01u, jbd2::Error::SuperblockChecksum); // stored csum
}

JBD2_TEST(tag_and_commit_crc_tamper_rejected) {
    const CanonicalFixture fixture = build_canonical_fixture();
    const jbd2::AuditPolicy policy = fixture.policy;
    const JournalImageBuilder& builder = fixture.builder;

    // Tamper a data block payload -> tag checksum failure.
    {
        std::vector<uint8_t> image = builder.image;
        const uint32_t data_block = builder.layout[1].data_blocks[0]; // tx11 tag0
        image[static_cast<std::size_t>(data_block) * builder.blocksize + 16] ^=
            0x01u;
        jbd2::Report report = jbd2::verify_jbd2_image(image, policy);
        JBD2_CHECK_EQ(report.error, jbd2::Error::TagChecksum);
    }

    // Tamper a tag's stored t_checksum -> tag checksum failure.
    {
        std::vector<uint8_t> image = builder.image;
        const uint32_t desc = builder.layout[0].descriptor_block;
        // tx10 tag0 starts at descriptor offset 12; t_checksum at +12.
        image[static_cast<std::size_t>(desc) * builder.blocksize + 12 + 12] ^=
            0x80u;
        jbd2::Report report = jbd2::verify_jbd2_image(image, policy);
        JBD2_CHECK_EQ(report.error, jbd2::Error::TagChecksum);
    }

    // Tamper commit block body (covered by commit checksum).
    {
        std::vector<uint8_t> image = builder.image;
        const uint32_t commit = builder.layout[0].commit_block;
        image[static_cast<std::size_t>(commit) * builder.blocksize + 24] ^=
            0x01u;
        jbd2::Report report = jbd2::verify_jbd2_image(image, policy);
        JBD2_CHECK_EQ(report.error, jbd2::Error::CommitChecksum);
    }

    // Tamper the stored commit checksum word itself.
    {
        std::vector<uint8_t> image = builder.image;
        const uint32_t commit = builder.layout[2].commit_block;
        image[static_cast<std::size_t>(commit) * builder.blocksize + 16] ^=
            0xFFu;
        jbd2::Report report = jbd2::verify_jbd2_image(image, policy);
        JBD2_CHECK_EQ(report.error, jbd2::Error::CommitChecksum);
    }
}

JBD2_TEST(superblock_structure_validation) {
    jbd2::AuditPolicy policy;
    policy.fs_total_blocks = 1'000'000;

    {
        // Valid full-size journal image with a valid superblock and an empty
        // zeroed ring: no complete transaction is found.
        JournalImageBuilder builder(1024, 64, 1);
        builder.finalize_superblock(0);
        jbd2::Report report = jbd2::verify_jbd2_image(builder.image, policy);
        JBD2_CHECK_EQ(report.error, jbd2::Error::NoCompleteTransaction);
    }
    {
        std::vector<uint8_t> image =
            build_superblock_image(jbd2::kJbd2MagicNumber ^ 0x01u);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadSuperblockMagic);
    }
    for (uint32_t bad_type : {1u, 2u, 5u, 0u}) {
        std::vector<uint8_t> image =
            build_superblock_image(jbd2::kJbd2MagicNumber, bad_type);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadSuperblockType);
    }
    for (uint32_t bad_bs : {0u, 512u, 768u, 700u, 131072u, 100000u}) {
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, bad_bs);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadBlockSize);
    }
    {
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 0);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadMaxLen);
    }
    {
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 64);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadFirst);
    }
    {
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64,
            100);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadFirst);
    }
    {
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1,
            64);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadStart);
    }
    {
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1,
            0);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadStart);
    }
}

JBD2_TEST(feature_combo_validation) {
    jbd2::AuditPolicy policy;
    policy.fs_total_blocks = 1'000'000;

    const uint32_t base =
        jbd2::kFeatureIncompatRevoke | jbd2::kFeatureIncompat64Bit |
        jbd2::kFeatureIncompatCsumV3;

    {
        // CSUM_V2 + CSUM_V3 together: illegal mutually-exclusive combo.
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1, 1,
            base | jbd2::kFeatureIncompatCsumV2);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadFeatures);
    }
    {
        // CSUM_V2 alone is unsupported by this tag3 verifier.
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1, 1,
            jbd2::kFeatureIncompat64Bit | jbd2::kFeatureIncompatCsumV2);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadFeatures);
    }
    {
        // Missing CSUM_V3.
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1, 1,
            jbd2::kFeatureIncompat64Bit);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadFeatures);
    }
    {
        // Unknown high feature bit.
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1, 1,
            base | 0x00000100u);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadFeatures);
    }
    {
        // Fast commit feature is outside the verified grammar.
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1, 1,
            base | jbd2::kFeatureIncompatFastCommit);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadFeatures);
    }
    {
        // CSUM_V3 but wrong checksum type code.
        std::vector<uint8_t> image = build_superblock_image(
            jbd2::kJbd2MagicNumber, jbd2::kBlockSuperblockV2, 1024, 64, 1, 1,
            base, jbd2::kChecksumTypeCrc32);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadChecksumType);
    }
}

JBD2_TEST(target_boundary_protected_and_journal_self) {
    {
        JournalImageBuilder builder = build_single_tx(999999, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::TargetOutOfFilesystem);
    }
    {
        // Block number equal to total blocks is already out of range.
        JournalImageBuilder builder = build_single_tx(1000, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::TargetOutOfFilesystem);
    }
    {
        JournalImageBuilder builder = build_single_tx(5000, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 100000;
        policy.protected_ranges.push_back({5000, 5002});
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::TargetProtectedRange);
    }
    {
        // Default boot-block protection covers block 0.
        JournalImageBuilder builder = build_single_tx(0, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 100000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::TargetProtectedRange);
    }
    {
        JournalImageBuilder builder = build_single_tx(7000, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 100000;
        policy.journal_ranges.push_back({7000, 7128});
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::TargetJournalSelf);
    }
    {
        // Half-open range end is not contained.
        JournalImageBuilder builder = build_single_tx(7128, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 100000;
        policy.journal_ranges.push_back({7000, 7128});
        jbd2::Report report = jbd2::verify_jbd2_image(builder.image, policy);
        JBD2_CHECK(report.ok());
        JBD2_CHECK_EQ(report.accepted_targets[0].block, 7128u);
    }
    {
        // Protected half-open range end is not contained.
        JournalImageBuilder builder = build_single_tx(5002, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 100000;
        policy.protected_ranges.push_back({5000, 5002});
        JBD2_CHECK(jbd2::verify_jbd2_image(builder.image, policy).ok());
    }
    {
        // Supplying outer ext4 geometry auto-protects sparse superblock
        // backups: group 1 backup for 1k blocks / 8192 blocks per group is
        // filesystem block 8193.
        JournalImageBuilder builder = build_single_tx(8193, 1);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1ULL << 20;
        policy.fs_block_size = 1024;
        policy.blocks_per_group = 8192;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::TargetProtectedRange);
    }
}

JBD2_TEST(malformed_revoke_r_count_rejected) {
    {
        JournalImageBuilder builder =
            build_single_tx(3000, 1, 1024, 64, {3000}, 8);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::BadRevokeCount);
    }
    {
        JournalImageBuilder builder =
            build_single_tx(3000, 1, 1024, 64, {3000}, 1028);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::BadRevokeCount);
    }
    {
        // r_count leaves a non-8-byte record remainder.
        JournalImageBuilder builder =
            build_single_tx(3000, 1, 1024, 64, {3000}, 20);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::BadRevokeCount);
    }
    {
        // Well-formed revoke (one 64-bit record) in the SAME transaction:
        // accepted structurally; per the audit rule only a LATER higher
        // sequence revoke suppresses a target.
        JournalImageBuilder builder = build_single_tx(3000, 1, 1024, 64,
                                                      {3000});
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        jbd2::Report report = jbd2::verify_jbd2_image(builder.image, policy);
        JBD2_CHECK(report.ok());
        JBD2_CHECK_EQ(report.suppressed_targets.size(), 0u);
        JBD2_CHECK_EQ(report.accepted_targets.size(), 1u);
    }
}

JBD2_TEST(sequence_and_header_violations) {
    {
        JournalImageBuilder builder(1024, 64, 1);
        builder.add_transaction(10,
                                {TagSpec{1000, pattern_block(1024, 1)}});
        builder.add_transaction(9,
                               {TagSpec{1001, pattern_block(1024, 2)}});
        builder.finalize_superblock(10);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(builder.image, policy).error,
                      jbd2::Error::BadHeaderSequence);
    }
    {
        JournalImageBuilder builder = build_single_tx(1000, 1);
        std::vector<uint8_t> image = builder.image;
        const uint32_t commit = builder.layout[0].commit_block;
        // Corrupt commit h_sequence (checked before the commit checksum).
        put_be32(image.data() + commit * builder.blocksize + 8, 999);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadHeaderSequence);
    }
    {
        JournalImageBuilder builder =
            build_single_tx(1000, 1, 1024, 64, {1234});
        std::vector<uint8_t> image = builder.image;
        const uint32_t revoke = builder.layout[0].revoke_block;
        put_be32(image.data() + revoke * builder.blocksize + 8, 4242);
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadHeaderSequence);
    }
    {
        // Non-zero garbage at the expected descriptor position is a hard
        // BadHeaderMagic rather than a silent end of log.
        JournalImageBuilder builder = build_single_tx(1000, 1);
        std::vector<uint8_t> image = builder.image;
        const uint32_t desc = builder.layout[0].descriptor_block;
        image[static_cast<std::size_t>(desc) * builder.blocksize] ^= 0xFFu;
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::BadHeaderMagic);
    }
    {
        // Truncated image: buffer stops inside the superblock.
        std::vector<uint8_t> truncated(512, 0);
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(truncated,
                                              jbd2::AuditPolicy{}).error,
                      jbd2::Error::TruncatedImage);
    }
    {
        // Image too short to contain the transaction blocks claimed by sb.
        std::vector<uint8_t> image = build_superblock_image();
        image.resize(1536); // superblock + partial first ring block
        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        JBD2_CHECK_EQ(jbd2::verify_jbd2_image(image, policy).error,
                      jbd2::Error::ShortBlockRead);
    }
}

JBD2_TEST(default_protected_ranges_helper) {
    std::vector<jbd2::BlockRange> ranges =
        jbd2::default_ext4_protected_ranges(1024, 8192, 1ULL << 20);
    auto covers = [&](uint64_t block) {
        for (const jbd2::BlockRange& range : ranges) {
            if (range.contains(block)) {
                return true;
            }
        }
        return false;
    };
    JBD2_CHECK(covers(0));   // boot sector
    JBD2_CHECK(covers(1));   // primary ext4 superblock at byte 1024 (1k fs)
    JBD2_CHECK(covers(8193));  // group 1 backup superblock
    JBD2_CHECK(covers(24577)); // group 3 = 3*8192 + 1
    JBD2_CHECK(covers(40961)); // group 5
    JBD2_CHECK(covers(57345)); // group 7
    JBD2_CHECK(covers(73729)); // group 9 = 3^2

    std::vector<jbd2::BlockRange> ranges4k =
        jbd2::default_ext4_protected_ranges(4096, 8192, 1ULL << 20);
    bool found_primary = false;
    bool found_group3 = false;
    for (const jbd2::BlockRange& range : ranges4k) {
        if (range.contains(0)) {
            found_primary = true; // sb at byte 1024 lives in block 0 for 4k
        }
        if (range.contains(3u * 8192u)) {
            found_group3 = true;
        }
    }
    JBD2_CHECK(found_primary && found_group3);
}

JBD2_TEST(non_standard_block_sizes) {
    for (uint32_t blocksize : {1024u, 2048u, 4096u, 16384u, 65536u}) {
        const uint32_t maxlen = (blocksize >= 16384u) ? 8u : 16u;
        JournalImageBuilder builder(blocksize, maxlen, 1);
        TagSpec tag;
        tag.target_block = 6000 + blocksize;
        tag.data = pattern_block(blocksize, 0x33);
        builder.add_transaction(
            21, {tag}, {static_cast<uint64_t>(tag.target_block)});
        builder.finalize_superblock(21);

        jbd2::AuditPolicy policy;
        policy.fs_total_blocks = 1'000'000;
        jbd2::Report report = jbd2::verify_jbd2_image(builder.image, policy);
        if (!report.ok()) {
            throw TestFailure("blocksize " + std::to_string(blocksize) +
                              " rejected: " + report.error_message);
        }
        JBD2_CHECK_EQ(report.superblock.blocksize, blocksize);
        JBD2_CHECK_EQ(report.transactions[0].tags[0].computed_checksum,
                      report.transactions[0].tags[0].stored_checksum);
        JBD2_CHECK_EQ(report.suppressed_targets.size(), 0u);
        JBD2_CHECK_EQ(report.accepted_targets.size(), 1u);
    }
}

// ---------------------------------------------------------------------------
// Fixture emission for the CLI/CTest smoke test.
// ---------------------------------------------------------------------------

int emit_fixtures(const std::string& directory) {
    std::ofstream marker(directory + "/.write-test", std::ios::trunc);
    if (!marker.good()) {
        std::cerr << "cannot open fixture directory: " << directory << "\n";
        return 2;
    }
    marker.close();
    std::remove((directory + "/.write-test").c_str());

    CanonicalFixture canonical = build_canonical_fixture();
    canonical.builder.write_to_file(directory + "/valid_multi.img");

    std::vector<uint8_t> tampered = canonical.builder.image;
    tampered[0x14] ^= 0xFFu;
    {
        std::ofstream out(directory + "/tampered_sb.img",
                          std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(tampered.data()),
                  static_cast<std::streamsize>(tampered.size()));
    }

    JournalImageBuilder out_of_fs = build_single_tx(999999, 1);
    out_of_fs.write_to_file(directory + "/out_of_fs.img");

    JournalImageBuilder self_journal = build_single_tx(7000, 1);
    self_journal.write_to_file(directory + "/self_journal.img");

    JournalImageBuilder bad_revoke =
        build_single_tx(3000, 1, 1024, 64, {3000}, 8);
    bad_revoke.write_to_file(directory + "/bad_revoke.img");

    JournalImageBuilder escape_only =
        JournalImageBuilder(1024, 64, 1);
    TagSpec escape_tag;
    escape_tag.target_block = 4242;
    escape_tag.data = magic_prefix_block(1024, 0x77);
    escape_only.add_transaction(5, {escape_tag});
    escape_only.finalize_superblock(5);
    escape_only.write_to_file(directory + "/escape_only.img");

    std::cout << "emitted JBD2 fixtures into " << directory << "\n";
    return 0;
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--emit-fixtures") {
        return emit_fixtures(argv[2]);
    }

    std::cout << "JBD2 verifier unit tests (" << test_registry().size()
              << " cases)\n";
    for (const TestCase& test_case : test_registry()) {
        const int checks_before = g_check_count;
        try {
            test_case.function();
            std::cout << "[PASS] " << test_case.name << " ("
                      << (g_check_count - checks_before) << " checks)\n";
        } catch (const TestFailure& failure) {
            ++g_failure_count;
            std::cerr << "[FAIL] " << test_case.name << ": " << failure.what()
                      << "\n";
        } catch (const std::exception& ex) {
            ++g_failure_count;
            std::cerr << "[ERROR] " << test_case.name << ": " << ex.what()
                      << "\n";
        }
    }

    std::cout << (g_failure_count == 0 ? "ALL TESTS PASSED" : "TESTS FAILED")
              << ": " << g_check_count << " checks, " << g_failure_count
              << " failed case(s)\n";
    return g_failure_count == 0 ? 0 : 1;
}
