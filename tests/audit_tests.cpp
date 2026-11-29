#include "ext4_htree_audit/ext4_htree_audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using ext4_htree_audit::ActiveDirectoryEntry;
using ext4_htree_audit::AuditOptions;
using ext4_htree_audit::AuditReport;
using ext4_htree_audit::Diagnostic;
using ext4_htree_audit::DiagnosticCode;
using ext4_htree_audit::DirectoryBlock;
using ext4_htree_audit::DirectoryImage;
using ext4_htree_audit::DirectoryMetadata;
using ext4_htree_audit::HashSeed;

int g_failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << message << "\n";
    }
}

void check_ok(const AuditReport& report, std::string_view label) {
    if (report.ok()) {
        return;
    }
    ++g_failures;
    std::cerr << "FAIL: " << label << " produced diagnostics:\n";
    for (const Diagnostic& diagnostic : report.diagnostics) {
        std::cerr << "  " << ext4_htree_audit::diagnostic_code_name(
                         diagnostic.code)
                  << " block=" << diagnostic.block_index
                  << " offset=" << diagnostic.offset << " "
                  << diagnostic.detail << "\n";
    }
}

void check_code(const AuditReport& report,
                DiagnosticCode code,
                std::string_view label) {
    if (report.has(code)) {
        return;
    }
    ++g_failures;
    std::cerr << "FAIL: " << label << " missing "
              << ext4_htree_audit::diagnostic_code_name(code) << "\n";
    for (const Diagnostic& diagnostic : report.diagnostics) {
        std::cerr << "  observed "
                  << ext4_htree_audit::diagnostic_code_name(
                         diagnostic.code)
                  << " block=" << diagnostic.block_index << "\n";
    }
}

void put16(DirectoryBlock& block, std::size_t offset, std::uint16_t value) {
    block[offset] = static_cast<std::uint8_t>(value & 0xffU);
    block[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

void put32(DirectoryBlock& block, std::size_t offset, std::uint32_t value) {
    block[offset] = static_cast<std::uint8_t>(value & 0xffU);
    block[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    block[offset + 2U] =
        static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    block[offset + 3U] =
        static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

std::size_t min_rec_len(std::size_t name_len) {
    return (8U + name_len + 3U) & ~static_cast<std::size_t>(3U);
}

DirectoryMetadata metadata_for_test(bool metadata_csum = true) {
    DirectoryMetadata metadata;
    for (std::size_t index = 0; index < metadata.uuid.size(); ++index) {
        metadata.uuid[index] =
            static_cast<std::uint8_t>(0xa0U + static_cast<std::uint8_t>(index));
    }
    metadata.dir_ino = 17U;
    metadata.dir_gen = 0x12345678U;
    metadata.hash_seed =
        HashSeed{0x11223344U, 0x55667788U, 0x99aabbccU, 0xddeeff00U};
    metadata.has_metadata_csum = metadata_csum;
    return metadata;
}

void finish_leaf(DirectoryBlock& block, const DirectoryMetadata& metadata) {
    const std::size_t leaf_end = block.size() - 12U;
    const std::size_t tail = leaf_end;
    put32(block, tail, 0U);
    put16(block, tail + 4U, 12U);
    put16(block, tail + 6U, 0xde00U);
    std::uint32_t checksum = 0U;
    if (metadata.has_metadata_csum) {
        const std::uint32_t seed = ext4_htree_audit::directory_checksum_seed(
            metadata.uuid, metadata.dir_ino, metadata.dir_gen);
        checksum = ext4_htree_audit::crc32c_ext4(seed, block.data(), leaf_end);
    }
    put32(block, tail + 8U, checksum);
}

void finish_dx(DirectoryBlock& block,
               const DirectoryMetadata& metadata,
               std::size_t entries_offset,
               std::uint16_t count) {
    const std::size_t tail = block.size() - 8U;
    put32(block, tail, 0U);
    std::uint32_t checksum = 0U;
    if (metadata.has_metadata_csum) {
        const std::uint32_t seed = ext4_htree_audit::directory_checksum_seed(
            metadata.uuid, metadata.dir_ino, metadata.dir_gen);
        const std::size_t table_end =
            entries_offset + static_cast<std::size_t>(count) * 8U;
        checksum = ext4_htree_audit::crc32c_ext4(seed, block.data(), table_end);
        checksum = ext4_htree_audit::crc32c_ext4(
            checksum, block.data() + tail, 4U);
        const std::array<std::uint8_t, 4> zero{};
        checksum = ext4_htree_audit::crc32c_ext4(
            checksum, zero.data(), zero.size());
    }
    put32(block, tail + 4U, checksum);
}

struct LeafEntry {
    std::string name;
    std::uint32_t inode = 1U;
    std::uint8_t file_type = 1U;
    std::uint16_t rec_len_override = 0U;
};

DirectoryBlock make_leaf(std::uint32_t block_size,
                         const DirectoryMetadata& metadata,
                         const std::vector<LeafEntry>& entries) {
    DirectoryBlock block(static_cast<std::size_t>(block_size), 0U);
    const std::size_t leaf_end = block.size() - 12U;
    if (entries.empty()) {
        put16(block, 4U, static_cast<std::uint16_t>(leaf_end));
    }
    std::size_t offset = 0U;
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const LeafEntry& entry = entries[index];
        const std::size_t minimum = min_rec_len(entry.name.size());
        const std::size_t remaining = leaf_end - offset;
        std::size_t rec_len = minimum;
        if (entry.rec_len_override != 0U) {
            rec_len = entry.rec_len_override;
        } else if (index + 1U == entries.size()) {
            rec_len = remaining;
        }
        if (rec_len > remaining) {
            rec_len = remaining;
        }
        put32(block, offset, entry.inode);
        put16(block, offset + 4U, static_cast<std::uint16_t>(rec_len));
        block[offset + 6U] = static_cast<std::uint8_t>(entry.name.size());
        block[offset + 7U] = entry.file_type;
        if (!entry.name.empty()) {
            std::memcpy(block.data() + offset + 8U, entry.name.data(),
                        entry.name.size());
        }
        offset += rec_len;
    }
    finish_leaf(block, metadata);
    return block;
}

struct Child {
    std::uint32_t hash = 0U;
    std::uint32_t block = 0U;
};

DirectoryBlock make_root(std::uint32_t block_size,
                         const DirectoryMetadata& metadata,
                         std::uint8_t indirect_levels,
                         const std::vector<Child>& children) {
    DirectoryBlock block(static_cast<std::size_t>(block_size), 0U);
    put32(block, 0U, metadata.dir_ino);
    put16(block, 4U, 12U);
    block[6U] = 1U;
    block[7U] = 2U;
    block[8U] = static_cast<std::uint8_t>('.');

    put32(block, 12U, 2U);
    put16(block, 16U, static_cast<std::uint16_t>(block_size - 12U));
    block[18U] = 2U;
    block[19U] = 2U;
    block[20U] = static_cast<std::uint8_t>('.');
    block[21U] = static_cast<std::uint8_t>('.');

    put32(block, 24U, 0U);
    block[28U] = 2U;
    block[29U] = 8U;
    block[30U] = indirect_levels;
    block[31U] = 0U;

    const std::uint16_t limit = static_cast<std::uint16_t>(
        (block.size() - 40U) / 8U);
    const auto count = static_cast<std::uint16_t>(children.size());
    put16(block, 32U, limit);
    put16(block, 34U, count);
    put32(block, 36U, children[0].block);
    for (std::size_t index = 1U; index < children.size(); ++index) {
        put32(block, 32U + index * 8U, children[index].hash);
        put32(block, 36U + index * 8U, children[index].block);
    }
    finish_dx(block, metadata, 32U, count);
    return block;
}

DirectoryBlock make_node(std::uint32_t block_size,
                         const DirectoryMetadata& metadata,
                         const std::vector<Child>& children) {
    DirectoryBlock block(static_cast<std::size_t>(block_size), 0U);
    put32(block, 0U, 0U);
    const std::uint16_t fake_rec = block_size >= 0xffffU
                                       ? 0xffffU
                                       : static_cast<std::uint16_t>(block_size);
    put16(block, 4U, fake_rec);
    block[6U] = 0U;
    block[7U] = 0U;

    const std::uint16_t limit = static_cast<std::uint16_t>(
        (block.size() - 16U) / 8U);
    const auto count = static_cast<std::uint16_t>(children.size());
    put16(block, 8U, limit);
    put16(block, 10U, count);
    put32(block, 12U, children[0].block);
    for (std::size_t index = 1U; index < children.size(); ++index) {
        put32(block, 8U + index * 8U, children[index].hash);
        put32(block, 12U + index * 8U, children[index].block);
    }
    finish_dx(block, metadata, 8U, count);
    return block;
}

DirectoryImage image_of(std::uint32_t block_size,
                        std::vector<DirectoryBlock> blocks) {
    DirectoryImage image;
    image.block_size = block_size;
    image.blocks = std::move(blocks);
    return image;
}

const ActiveDirectoryEntry* find_entry(const AuditReport& report,
                                       std::string_view name) {
    for (const ActiveDirectoryEntry& entry : report.entries) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

void test_crc32c_vectors() {
    const std::string vector = "123456789";
    const auto* bytes =
        reinterpret_cast<const std::uint8_t*>(vector.data());
    check(ext4_htree_audit::crc32c(bytes, vector.size()) == 0xe3069283U,
          "standard CRC32C check vector");
    check(ext4_htree_audit::crc32c_ext4(
              0xffffffffU, bytes, vector.size()) == 0x1cf96d7cU,
          "ext4 CRC32C uses no final XOR");

    const std::array<std::uint8_t, 4> raw{0U, 1U, 2U, 3U};
    std::uint32_t manual = 0xffffffffU;
    manual = ext4_htree_audit::crc32c_ext4(manual, raw.data(), raw.size());
    check(manual == ext4_htree_audit::crc32c_ext4(
                         0xffffffffU, raw.data(), raw.size()),
          "ext4 CRC32C raw API is deterministic");
}

void test_tea_hash_vectors() {
    const HashSeed default_seed{
        0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U};
    const auto hash = ext4_htree_audit::dir_hash_tea("abc", default_seed);
    check(hash.hash == 0xb1435ec4U, "TEA abc major hash");
    check(hash.minor_hash == 0x3f7eaa0eU, "TEA abc minor hash");
    check((hash.hash & 1U) == 0U, "TEA major hash clears collision bit");

    const std::array<char, 5> non_ascii{
        static_cast<char>(0x80), static_cast<char>(0x81),
        static_cast<char>(0x82), static_cast<char>(0x83),
        static_cast<char>(0x84)};
    const std::string_view non_ascii_name(non_ascii.data(),
                                          non_ascii.size());
    const auto non_ascii_hash =
        ext4_htree_audit::dir_hash_tea(non_ascii_name, default_seed);
    check(non_ascii_hash.hash == 0x21e3a154U,
          "TEA non-ASCII signed major hash");
    check(non_ascii_hash.minor_hash == 0x90112c3dU,
          "TEA non-ASCII signed minor hash");
}

void test_valid_single_level_with_crc() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock leaf = make_leaf(
        block_size, metadata,
        {{"alpha", 101U, 1U, 0U},
         {"beta", 102U, 1U, 0U},
         {"gamma", 103U, 2U, 0U}});
    DirectoryBlock root = make_root(
        block_size, metadata, 0U, {{0U, 1U}});
    const DirectoryImage image = image_of(block_size, {root, leaf});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image, metadata);
    check_ok(report, "valid single-level HTree");
    check(report.entries.size() == 3U, "all active entries enumerated");
    check(report.leaf_blocks.size() == 1U, "one leaf block");
    check(find_entry(report, "beta") != nullptr, "beta visible");
}

void test_contiguous_image_api() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock leaf =
        make_leaf(block_size, metadata, {{"flat", 111U, 1U, 0U}});
    DirectoryBlock root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    std::vector<std::uint8_t> flat;
    flat.insert(flat.end(), root.begin(), root.end());
    flat.insert(flat.end(), leaf.begin(), leaf.end());
    const AuditReport report = ext4_htree_audit::audit_directory(
        flat.data(), flat.size(), block_size, metadata);
    check_ok(report, "contiguous directory stream API");

    const AuditReport bad_size = ext4_htree_audit::audit_directory(
        flat.data(), flat.size(), 1000U, metadata);
    check_code(bad_size, DiagnosticCode::INVALID_BLOCK_SIZE,
               "non-power-of-two block size");
}

void test_valid_collision_continuation() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    const HashSeed& seed = metadata.hash_seed;
    const std::uint32_t collision =
        ext4_htree_audit::dir_hash_tea("entry-75521", seed).hash;
    check(collision == 0x4de0466eU, "known TEA collision fixture");
    check(ext4_htree_audit::dir_hash_tea("entry-98704", seed).hash ==
              collision,
          "collision fixture names share a major hash");

    DirectoryBlock low_leaf = make_leaf(
        block_size, metadata, {{"delta", 201U, 1U, 0U}});
    DirectoryBlock collision_leaf_a = make_leaf(
        block_size, metadata, {{"entry-75521", 202U, 1U, 0U}});
    DirectoryBlock collision_leaf_b = make_leaf(
        block_size, metadata, {{"entry-98704", 203U, 1U, 0U}});
    DirectoryBlock root = make_root(
        block_size, metadata, 0U,
        {{0U, 1U}, {collision, 2U}, {collision | 1U, 3U}});
    const DirectoryImage image =
        image_of(block_size, {root, low_leaf, collision_leaf_a,
                              collision_leaf_b});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image, metadata);
    check_ok(report, "valid collision continuation HTree");
    check(report.entries.size() == 3U, "collision leaves enumerated");
}

void test_valid_double_level_minor_hash_routing() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    const HashSeed& seed = metadata.hash_seed;
    const auto first_minor =
        ext4_htree_audit::dir_hash_tea("first", seed).minor_hash;
    const auto second_minor =
        ext4_htree_audit::dir_hash_tea("second", seed).minor_hash;
    const auto first_major =
        ext4_htree_audit::dir_hash_tea("first", seed).hash;
    const auto second_major =
        ext4_htree_audit::dir_hash_tea("second", seed).hash;
    const std::uint32_t low_minor = std::min(first_minor, second_minor);
    const std::uint32_t boundary = (low_minor & ~1U) + 2U;
    LeafEntry first{"first", 301U, 1U, 0U};
    LeafEntry second{"second", 302U, 1U, 0U};
    DirectoryBlock leaf_a;
    DirectoryBlock leaf_b;
    if (first_minor < boundary) {
        leaf_a = make_leaf(block_size, metadata, {first});
        leaf_b = make_leaf(block_size, metadata, {second});
    } else {
        leaf_a = make_leaf(block_size, metadata, {second});
        leaf_b = make_leaf(block_size, metadata, {first});
    }
    DirectoryBlock node = make_node(
        block_size, metadata, {{0U, 2U}, {boundary, 3U}});
    DirectoryBlock root = make_root(
        block_size, metadata, 1U, {{0U, 1U}});
    const DirectoryImage image =
        image_of(block_size, {root, node, leaf_a, leaf_b});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image, metadata);
    check_ok(report, "valid double-level HTree using minor-hash node keys");
    check(report.entries.size() == 2U, "double-level entries enumerated");
    check(first_major != second_major, "fixture majors differ");
}

void test_valid_64k_block() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 65536U;
    DirectoryBlock leaf = make_leaf(
        block_size, metadata, {{"large-block", 351U, 1U, 0U}});
    DirectoryBlock node =
        make_node(block_size, metadata, {{0U, 2U}});
    DirectoryBlock root =
        make_root(block_size, metadata, 1U, {{0U, 1U}});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, node, leaf}), metadata);
    check_ok(report, "valid 64 KiB HTree directory");
    check(report.entries.size() == 1U, "64 KiB leaf enumerated");
}

void test_index_loop() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock node = make_node(
        block_size, metadata, {{0U, 0U}});
    DirectoryBlock root = make_root(
        block_size, metadata, 1U, {{0U, 1U}});
    const DirectoryImage image = image_of(block_size, {root, node});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image, metadata);
    check_code(report, DiagnosticCode::DX_INDEX_LOOP, "ancestor index loop");
    check(report.entries.empty(), "loop does not enumerate fake leaves");
}

void test_hash_order() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock root = make_root(
        block_size, metadata, 0U,
        {{0U, 1U}, {0x80000000U, 2U}, {0x40000000U, 3U}});
    const DirectoryImage image = image_of(
        block_size,
        {root, make_leaf(block_size, metadata, {}),
         make_leaf(block_size, metadata, {}),
         make_leaf(block_size, metadata, {})});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image, metadata);
    check_code(report, DiagnosticCode::DX_HASH_ORDER, "descending dx hash");
}

void test_index_count_and_block_bounds() {
    const auto metadata = metadata_for_test(false);
    const std::uint32_t block_size = 1024U;
    DirectoryBlock count_root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    put16(count_root, 34U, 0U);
    const AuditReport count_report = ext4_htree_audit::audit_directory(
        image_of(block_size, {count_root}), metadata);
    check_code(count_report, DiagnosticCode::DX_COUNT_INVALID,
               "zero dx_countlimit count");

    DirectoryBlock block_root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    const AuditReport block_report = ext4_htree_audit::audit_directory(
        image_of(block_size, {block_root}), metadata);
    check_code(block_report, DiagnosticCode::DX_BLOCK_OUT_OF_RANGE,
               "dx_entry block outside the stream");
}

void test_leaf_tail_checksum_tamper() {
    auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock leaf =
        make_leaf(block_size, metadata, {{"file", 401U, 1U, 0U}});
    leaf[leaf.size() - 4U] ^= 0x01U;
    DirectoryBlock root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, leaf}), metadata);
    check_code(report, DiagnosticCode::DIRENT_TAIL_CHECKSUM_MISMATCH,
               "tampered leaf tail checksum");
}

void test_index_tail_checksum_tamper() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    root[root.size() - 4U] ^= 0x80U;
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size,
                 {root, make_leaf(block_size, metadata, {})}),
        metadata);
    check_code(report, DiagnosticCode::DX_CHECKSUM_MISMATCH,
               "tampered dx_tail checksum");
}

void test_rec_len_overflow() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock leaf =
        make_leaf(block_size, metadata, {{"bad", 501U, 1U, 0U}});
    put16(leaf, 4U, 7U);
    finish_leaf(leaf, metadata);
    DirectoryBlock root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, leaf}), metadata);
    check_code(report, DiagnosticCode::DIRENT_REC_LEN_INVALID,
               "unaligned rec_len");
}

void test_hidden_slack_payload() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    std::vector<LeafEntry> entries{
        {"evil", 601U, 1U, 28U},
        {"", 0U, 0U, 0U},
    };
    DirectoryBlock leaf = make_leaf(block_size, metadata, entries);
    put32(leaf, 12U, 0x4444U);
    put16(leaf, 16U, 12U);
    leaf[18U] = 1U;
    leaf[19U] = 1U;
    leaf[20U] = static_cast<std::uint8_t>('x');
    finish_leaf(leaf, metadata);
    DirectoryBlock root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, leaf}), metadata);
    check_code(report, DiagnosticCode::REC_LEN_HIDDEN_PAYLOAD,
               "fake dirent in slack space");
    const Diagnostic* diagnostic =
        report.first(DiagnosticCode::REC_LEN_HIDDEN_PAYLOAD);
    check(diagnostic != nullptr && diagnostic->offset == 12U,
          "hidden payload offset points at fake dirent");
}

void test_slack_policy_threshold() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock leaf = make_leaf(
        block_size, metadata,
        {{"pad", 611U, 1U, 16U}, {"", 0U, 0U, 0U}});
    leaf[15U] = 0x7eU;
    finish_leaf(leaf, metadata);
    DirectoryBlock root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    const DirectoryImage image = image_of(block_size, {root, leaf});

    const AuditReport strict = ext4_htree_audit::audit_directory(
        image, metadata);
    check_code(strict, DiagnosticCode::REC_LEN_HIDDEN_PAYLOAD,
               "default slack threshold flags one hidden byte");

    AuditOptions options;
    options.max_slack_payload_bytes = 4U;
    const AuditReport tolerant = ext4_htree_audit::audit_directory(
        image, metadata, options);
    check_ok(tolerant, "configured slack threshold tolerates short payload");
}

void test_bad_file_type_and_name() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock leaf = make_leaf(
        block_size, metadata,
        {{"bad/name", 621U, 0U, 0U}, {"valid", 622U, 1U, 0U}});
    DirectoryBlock root =
        make_root(block_size, metadata, 0U, {{0U, 1U}});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, leaf}), metadata);
    check_code(report, DiagnosticCode::DIRENT_NAME_INVALID,
               "active name with slash");
    check_code(report, DiagnosticCode::DIRENT_FILE_TYPE_INVALID,
               "active file type outside [1, 7]");
}

void test_bad_root_info_and_node_fake() {
    auto metadata = metadata_for_test(false);
    const std::uint32_t block_size = 1024U;
    DirectoryBlock root = make_root(
        block_size, metadata, 1U, {{0U, 1U}});
    root[28U] = 1U;
    DirectoryBlock node =
        make_node(block_size, metadata, {{0U, 2U}});
    DirectoryBlock leaf = make_leaf(block_size, metadata, {});
    const AuditReport root_report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, node, leaf}), metadata);
    check_code(root_report, DiagnosticCode::DX_ROOT_INFO_INVALID,
               "non-TEA dx_root_info");
    check(root_report.orphan_block_count == 0U,
          "unparseable root does not cascade orphan diagnostics");

    metadata = metadata_for_test();
    DirectoryBlock good_root =
        make_root(block_size, metadata, 1U, {{0U, 1U}});
    DirectoryBlock bad_node =
        make_node(block_size, metadata, {{0U, 2U}});
    put32(bad_node, 0U, 99U);
    finish_dx(bad_node, metadata, 8U, 1U);
    const AuditReport node_report = ext4_htree_audit::audit_directory(
        image_of(block_size, {good_root, bad_node,
                              make_leaf(block_size, metadata, {})}),
        metadata);
    check_code(node_report, DiagnosticCode::DX_NODE_FAKE_INVALID,
               "non-empty dx_node fake dirent");
}

void test_hash_wrong_leaf() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    const std::uint32_t hidden_hash =
        ext4_htree_audit::dir_hash_tea("hidden", metadata.hash_seed).hash;
    const std::uint32_t boundary = hidden_hash + 2U;
    check((boundary & 1U) == 0U, "fixture routing boundary is normalized");
    DirectoryBlock root = make_root(
        block_size, metadata, 0U, {{0U, 1U}, {boundary, 2U}});
    DirectoryBlock leaf_a = make_leaf(block_size, metadata, {});
    DirectoryBlock leaf_b =
        make_leaf(block_size, metadata, {{"hidden", 701U, 1U, 0U}});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, leaf_a, leaf_b}), metadata);
    check_code(report, DiagnosticCode::LEAF_HASH_RANGE_MISMATCH,
               "file in wrong hash leaf");
}

void test_duplicate_name_across_leaves() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    const std::uint32_t collision =
        ext4_htree_audit::dir_hash_tea("entry-75521",
                                       metadata.hash_seed)
            .hash;
    DirectoryBlock leaf_a =
        make_leaf(block_size, metadata, {{"entry-75521", 801U, 1U, 0U}});
    DirectoryBlock leaf_b =
        make_leaf(block_size, metadata, {{"entry-75521", 802U, 1U, 0U}});
    DirectoryBlock root = make_root(
        block_size, metadata, 0U,
        {{0U, 1U}, {collision, 2U}, {collision | 1U, 3U}});
    const AuditReport report = ext4_htree_audit::audit_directory(
        image_of(block_size,
                 {root, make_leaf(block_size, metadata, {}), leaf_a,
                  leaf_b}),
        metadata);
    check_code(report, DiagnosticCode::DUPLICATE_NAME,
               "cross-leaf duplicate name");
}

void test_dag_alias_and_orphan() {
    const auto metadata = metadata_for_test();
    const std::uint32_t block_size = 1024U;
    DirectoryBlock shared = make_leaf(block_size, metadata, {});
    DirectoryBlock root = make_root(
        block_size, metadata, 0U, {{0U, 1U}, {0x40000000U, 1U}});
    DirectoryBlock orphan = make_leaf(block_size, metadata, {});
    const AuditReport alias_report = ext4_htree_audit::audit_directory(
        image_of(block_size, {root, shared, orphan}), metadata);
    check_code(alias_report, DiagnosticCode::DX_DAG_ALIAS,
               "shared leaf alias");
    check_code(alias_report, DiagnosticCode::ORPHAN_BLOCK,
               "unreferenced directory block");
    check(alias_report.orphan_block_count == 1U, "exactly one orphan");
}

}  // namespace

int main() {
    test_crc32c_vectors();
    test_tea_hash_vectors();
    test_valid_single_level_with_crc();
    test_contiguous_image_api();
    test_valid_collision_continuation();
    test_valid_double_level_minor_hash_routing();
    test_valid_64k_block();
    test_index_loop();
    test_hash_order();
    test_index_count_and_block_bounds();
    test_leaf_tail_checksum_tamper();
    test_index_tail_checksum_tamper();
    test_rec_len_overflow();
    test_hidden_slack_payload();
    test_slack_policy_threshold();
    test_bad_file_type_and_name();
    test_bad_root_info_and_node_fake();
    test_hash_wrong_leaf();
    test_duplicate_name_across_leaves();
    test_dag_alias_and_orphan();

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all ext4 HTree audit tests passed\n";
    return 0;
}
