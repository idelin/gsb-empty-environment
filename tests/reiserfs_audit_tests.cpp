#include "reiserfs_audit.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kBlockSize = 4096;
constexpr std::uint32_t kBlockCount = 160;
constexpr std::uint32_t kBitmapBlock = 17;
constexpr std::uint32_t kJournalStart = 18;
constexpr std::uint32_t kJournalBlocks = 2;
constexpr std::uint32_t kRootBlock = 20;

struct TestKey {
    std::uint32_t dir_id;
    std::uint32_t objectid;
    std::uint64_t offset;
    std::uint8_t type;
};

TestKey key(std::uint32_t dir_id, std::uint32_t objectid, std::uint64_t offset,
            std::uint8_t type) {
    return TestKey{dir_id, objectid, offset, type};
}

struct TestItem {
    TestKey item_key;
    Bytes body;
};

std::uint64_t block_offset(std::uint32_t block) {
    return static_cast<std::uint64_t>(block) * kBlockSize;
}

void put16(Bytes &image, std::uint64_t offset, std::uint16_t value) {
    image[offset] = static_cast<std::uint8_t>(value & 0xffU);
    image[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
}

void put32(Bytes &image, std::uint64_t offset, std::uint32_t value) {
    image[offset] = static_cast<std::uint8_t>(value & 0xffU);
    image[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
    image[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
    image[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
}

void put64(Bytes &image, std::uint64_t offset, std::uint64_t value) {
    put32(image, offset, static_cast<std::uint32_t>(value & 0xffffffffULL));
    put32(image, offset + 4, static_cast<std::uint32_t>(value >> 32));
}

void put_key(Bytes &image, std::uint64_t offset, const TestKey &value) {
    put32(image, offset, value.dir_id);
    put32(image, offset + 4, value.objectid);
    const std::uint64_t packed =
        (value.offset & ((1ULL << 60) - 1ULL)) |
        (static_cast<std::uint64_t>(value.type & 0x0fU) << 60);
    put64(image, offset + 8, packed);
}

void write_block_head(Bytes &image, std::uint32_t block, std::uint16_t level,
                      std::uint16_t item_count, std::uint16_t free_space) {
    const std::uint64_t base = block_offset(block);
    put16(image, base, level);
    put16(image, base + 2, item_count);
    put16(image, base + 4, free_space);
    put16(image, base + 6, 0);
}

void write_internal(Bytes &image, std::uint32_t block, std::uint16_t level,
                    const std::vector<TestKey> &keys,
                    const std::vector<std::uint32_t> &children) {
    const std::uint64_t n = keys.size();
    const std::uint64_t child_start = 24 + n * 16;
    const std::uint64_t child_end = child_start + (n + 1) * 8;
    const std::uint16_t free_space =
        static_cast<std::uint16_t>(kBlockSize - child_end);
    write_block_head(image, block, level,
                     static_cast<std::uint16_t>(n), free_space);
    const std::uint64_t base = block_offset(block);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        put_key(image, base + 24 + i * 16, keys[i]);
    }
    for (std::size_t i = 0; i < children.size(); ++i) {
        const std::uint64_t off = base + child_start + i * 8;
        put32(image, off, children[i]);
        put16(image, off + 4, static_cast<std::uint16_t>(kBlockSize));
    }
}

void write_leaf(Bytes &image, std::uint32_t block,
                const std::vector<TestItem> &items) {
    std::uint64_t total_length = 0;
    for (const TestItem &item : items) {
        total_length += item.body.size();
    }
    const std::uint64_t header_end = 24 + items.size() * 24;
    if (header_end + total_length > kBlockSize) {
        std::cerr << "test fixture leaf too large\n";
        std::abort();
    }
    const std::uint16_t free_space =
        static_cast<std::uint16_t>(kBlockSize - header_end - total_length);
    write_block_head(image, block, 1,
                     static_cast<std::uint16_t>(items.size()), free_space);

    const std::uint64_t base = block_offset(block);
    std::uint64_t cursor = kBlockSize;
    for (std::size_t i = 0; i < items.size(); ++i) {
        cursor -= items[i].body.size();
        const std::uint64_t head = base + 24 + i * 24;
        put_key(image, head, items[i].item_key);
        put16(image, head + 16, 0xffffU);
        put16(image, head + 18,
              static_cast<std::uint16_t>(items[i].body.size()));
        put16(image, head + 20, static_cast<std::uint16_t>(cursor));
        put16(image, head + 22, 1);
        std::copy(items[i].body.begin(), items[i].body.end(),
                  image.begin() + base + cursor);
    }
}

Bytes indirect_body(const std::vector<std::uint32_t> &blocks) {
    Bytes body(blocks.size() * 4);
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const std::uint64_t off = i * 4;
        put32(body, off, blocks[i]);
    }
    return body;
}

Bytes stat_body() {
    Bytes body(8);
    for (std::size_t i = 0; i < body.size(); ++i) {
        body[i] = static_cast<std::uint8_t>(0xa0U + i);
    }
    return body;
}

void set_bit(Bytes &image, std::uint32_t block) {
    const std::uint64_t bitmap_offset = block_offset(kBitmapBlock);
    const std::uint64_t byte = bitmap_offset + block / 8;
    image[byte] |= static_cast<std::uint8_t>(1U << (block % 8));
}

Bytes make_valid_image() {
    Bytes image(static_cast<std::size_t>(kBlockSize) * kBlockCount);
    const std::uint64_t sb = reiserfs::kSuperblockOffset;
    put32(image, sb + 0, kBlockCount);
    put32(image, sb + 4, 0);
    put32(image, sb + 8, kRootBlock);
    put32(image, sb + 12, kJournalStart);
    put32(image, sb + 16, 0);
    put32(image, sb + 20, kJournalBlocks);
    put32(image, sb + 24, 1);
    put32(image, sb + 28, 0x12345678U);
    put32(image, sb + 32, 1);
    put32(image, sb + 36, 1);
    put32(image, sb + 40, 1);
    put16(image, sb + 44, static_cast<std::uint16_t>(kBlockSize));
    put16(image, sb + 46, 0);
    put16(image, sb + 48, 0);
    put16(image, sb + 50, 1);
    const char magic[] = "ReIsEr2Fs";
    std::copy(magic, magic + 9, image.begin() + sb + 52);
    put16(image, sb + 62, 1);
    put32(image, sb + 64, 3);
    put16(image, sb + 68, 3);
    put16(image, sb + 70, 1);
    put16(image, sb + 72, 2);
    put16(image, sb + 74, 0);

    write_internal(image, kRootBlock, 3,
                   {key(1, 200, 0, 0), key(1, 400, 0, 0)},
                   {21, 22, 23});
    write_internal(image, 21, 2, {key(1, 50, 0, 0)}, {30, 31});
    write_internal(image, 22, 2, {key(1, 300, 0, 0)}, {32, 33});
    write_internal(image, 23, 2, {key(1, 500, 0, 0)}, {34, 35});

    write_leaf(image, 30,
               {TestItem{key(1, 10, 0, 0), stat_body()},
                TestItem{key(1, 10, 0, 1), indirect_body({60, 61})}});
    write_leaf(image, 31,
               {TestItem{key(1, 50, 0, 0), stat_body()},
                TestItem{key(1, 50, 0, 1), indirect_body({62, 63})}});
    write_leaf(image, 32,
               {TestItem{key(1, 200, 0, 0), stat_body()},
                TestItem{key(1, 200, 0, 1), indirect_body({64, 65})}});
    write_leaf(image, 33,
               {TestItem{key(1, 300, 0, 0), stat_body()},
                TestItem{key(1, 300, 0, 1), indirect_body({66, 67})}});
    write_leaf(image, 34,
               {TestItem{key(1, 400, 0, 0), stat_body()},
                TestItem{key(1, 400, 0, 1), indirect_body({68, 69})}});
    write_leaf(image, 35,
               {TestItem{key(1, 500, 0, 0), stat_body()},
                TestItem{key(1, 500, 0, 1), indirect_body({70, 71})}});

    for (std::uint32_t block = 0; block <= 23; ++block) {
        set_bit(image, block);
    }
    for (std::uint32_t block = 30; block <= 35; ++block) {
        set_bit(image, block);
    }
    for (std::uint32_t block = 60; block <= 71; ++block) {
        set_bit(image, block);
    }

    std::uint32_t free_blocks = 0;
    for (std::uint32_t block = 0; block < kBlockCount; ++block) {
        const std::uint64_t byte = block_offset(kBitmapBlock) + block / 8;
        const bool allocated =
            (image[byte] & static_cast<std::uint8_t>(1U << (block % 8))) != 0;
        if (!allocated) {
            ++free_blocks;
        }
    }
    put32(image, sb + 4, free_blocks);
    return image;
}

bool has_code(const reiserfs::AuditReport &report,
              reiserfs::DiagnosticCode code) {
    return std::any_of(report.diagnostics.begin(), report.diagnostics.end(),
                       [code](const reiserfs::Diagnostic &diagnostic) {
                           return diagnostic.code == code;
                       });
}

int failures = 0;

void check(bool condition, const std::string &message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << "\n";
    }
}

void check_valid(const Bytes &image, const std::string &context) {
    const reiserfs::AuditReport report =
        reiserfs::audit_image_bytes(image.data(), image.size());
    check(report.ok(), context + " should pass: " + report.summary());
    check(report.stats.tree_nodes_visited == 10, context + " node count");
    check(report.stats.leaf_items == 12, context + " leaf item count");
    check(report.stats.indirect_items == 6, context + " indirect item count");
    check(report.stats.indirect_blocks == 12,
          context + " indirect block count");
}

void check_diagnostic(const Bytes &image, reiserfs::DiagnosticCode code,
                      const std::string &context) {
    const reiserfs::AuditReport report =
        reiserfs::audit_image_bytes(image.data(), image.size());
    check(!report.ok(), context + " must fail");
    check(has_code(report, code),
          context + " must report " + reiserfs::diagnostic_code_name(code) +
              ": " + report.summary());
}

void test_valid_image() {
    const Bytes image = make_valid_image();
    check_valid(image, "valid three-level tree");

    Bytes magic3 = image;
    const char magic3_text[] = "ReIsEr3Fs";
    std::copy(magic3_text, magic3_text + 9,
              magic3.begin() + reiserfs::kSuperblockOffset + 52);
    check_valid(magic3, "ReIsEr3Fs magic");
}

void test_internal_key_order() {
    Bytes image = make_valid_image();
    put32(image, block_offset(kRootBlock) + 24 + 4, 500);
    check_diagnostic(image, reiserfs::DiagnosticCode::InternalKeyOrder,
                     "inverted root separator");
}

void test_cycle() {
    Bytes image = make_valid_image();
    const std::uint64_t first_child =
        block_offset(kRootBlock) + 24 + 2 * 16;
    put32(image, first_child, kRootBlock);
    check_diagnostic(image, reiserfs::DiagnosticCode::NodeCycle,
                     "child pointer cycle");
}

void test_leaf_overlap() {
    Bytes image = make_valid_image();
    const std::uint64_t leaf = block_offset(30);
    put16(image, leaf + 24 + 24 + 20, 4088);
    check_diagnostic(image, reiserfs::DiagnosticCode::LeafItemOverlap,
                     "overlapping leaf item bodies");
}

void test_leaf_item_bounds_and_free_space() {
    Bytes image = make_valid_image();
    put16(image, block_offset(30) + 24 + 20, 10);
    check_diagnostic(image, reiserfs::DiagnosticCode::LeafItemOutOfBounds,
                     "leaf item before the header area");

    Bytes free_space = make_valid_image();
    put16(free_space, block_offset(30) + 4,
          static_cast<std::uint16_t>(kBlockSize - 24 - 2 * 24 - 16 + 1));
    check_diagnostic(free_space,
                     reiserfs::DiagnosticCode::LeafFreeSpaceMismatch,
                     "leaf free-space mismatch");
}

void test_leaf_key_parent_bound() {
    Bytes image = make_valid_image();
    const std::uint64_t leaf = block_offset(30);
    put32(image, leaf + 24 + 4, 250);
    put32(image, leaf + 24 + 24 + 4, 250);
    check_diagnostic(image, reiserfs::DiagnosticCode::LeafKeyOutOfBounds,
                     "leaf key outside parent separator bound");
}

void test_cross_object_duplicate() {
    Bytes image = make_valid_image();
    const std::uint64_t leaf = block_offset(31);
    put32(image, leaf + 4080, 60);
    check_diagnostic(image, reiserfs::DiagnosticCode::DuplicateBlockAcrossObjects,
                     "physical block shared by two files");
}

void test_indirect_reserved_and_free() {
    Bytes image = make_valid_image();
    const std::uint64_t leaf = block_offset(30);
    put32(image, leaf + 4080, kBitmapBlock);
    check_diagnostic(image, reiserfs::DiagnosticCode::IndirectBlockReserved,
                     "indirect reference into bitmap reserved area");

    Bytes free_image = make_valid_image();
    put32(free_image, block_offset(30) + 4080, 72);
    check_diagnostic(free_image, reiserfs::DiagnosticCode::IndirectBlockFree,
                     "indirect reference to a free block");

    Bytes journal_image = make_valid_image();
    put32(journal_image, block_offset(30) + 4080, kJournalStart);
    check_diagnostic(journal_image, reiserfs::DiagnosticCode::IndirectBlockReserved,
                     "indirect reference into journal");

    Bytes metadata_image = make_valid_image();
    put32(metadata_image, block_offset(30) + 4080, kRootBlock);
    check_diagnostic(metadata_image,
                     reiserfs::DiagnosticCode::IndirectBlockIsMetadata,
                     "indirect reference to a formatted tree node");
}

void test_child_out_of_range() {
    Bytes image = make_valid_image();
    const std::uint64_t first_child =
        block_offset(kRootBlock) + 24 + 2 * 16;
    put32(image, first_child, kBlockCount);
    check_diagnostic(image, reiserfs::DiagnosticCode::InternalChildOutOfRange,
                     "child pointer outside block count");
}

void test_superblock_validation() {
    Bytes image = make_valid_image();
    image[reiserfs::kSuperblockOffset + 52] = 'X';
    check_diagnostic(image, reiserfs::DiagnosticCode::BadMagic,
                     "invalid superblock magic");

    Bytes short_blocks = make_valid_image();
    put16(short_blocks, reiserfs::kSuperblockOffset + 44, 2048);
    check_diagnostic(short_blocks, reiserfs::DiagnosticCode::BadBlockSize,
                     "undersized block size");

    Bytes bad_height = make_valid_image();
    put16(bad_height, reiserfs::kSuperblockOffset + 68, 6);
    check_diagnostic(bad_height, reiserfs::DiagnosticCode::BadTreeHeight,
                     "tree height above five");

    Bytes bad_bitmap = make_valid_image();
    put16(bad_bitmap, reiserfs::kSuperblockOffset + 70, 0);
    check_diagnostic(bad_bitmap, reiserfs::DiagnosticCode::BadBitmapCount,
                     "zero bitmap count");

    Bytes bad_root = make_valid_image();
    put32(bad_root, reiserfs::kSuperblockOffset + 8, kBlockCount);
    check_diagnostic(bad_root, reiserfs::DiagnosticCode::BadRootBlock,
                     "root block outside filesystem");
}

void test_node_level_and_read_bounds() {
    Bytes image = make_valid_image();
    put16(image, block_offset(kRootBlock), 2);
    check_diagnostic(image, reiserfs::DiagnosticCode::BadNodeLevel,
                     "root level does not match s_tree_height");
}

void test_journal_validation() {
    Bytes out_of_range = make_valid_image();
    put32(out_of_range, reiserfs::kSuperblockOffset + 12, 159);
    put32(out_of_range, reiserfs::kSuperblockOffset + 20, 2);
    check_diagnostic(out_of_range, reiserfs::DiagnosticCode::JournalOutOfRange,
                     "journal beyond block count");

    Bytes reserved_overlap = make_valid_image();
    put32(reserved_overlap, reiserfs::kSuperblockOffset + 12, 16);
    put32(reserved_overlap, reiserfs::kSuperblockOffset + 20, 2);
    check_diagnostic(reserved_overlap,
                     reiserfs::DiagnosticCode::JournalOverlapsReserved,
                     "journal overlapping the superblock");
}

void test_tree_node_marked_free() {
    Bytes image = make_valid_image();
    const std::uint64_t byte = block_offset(kBitmapBlock) + 30 / 8;
    image[byte] &= static_cast<std::uint8_t>(~(1U << (30 % 8)));
    check_diagnostic(image, reiserfs::DiagnosticCode::TreeNodeMarkedFree,
                     "formatted node marked free");
}

void test_file_reader() {
    const Bytes image = make_valid_image();
    const char *tmpdir = std::getenv("TMPDIR");
    std::string path =
        std::string(tmpdir != nullptr ? tmpdir : ".") +
        "/reiserfs_audit_fixture.img";
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(image.data()),
                  static_cast<std::streamsize>(image.size()));
        check(static_cast<bool>(out), "write fixture image");
    }
    const reiserfs::AuditReport report = reiserfs::audit_image_file(path);
    check(report.ok(), "file-backed valid image: " + report.summary());
    std::remove(path.c_str());

    const reiserfs::AuditReport missing =
        reiserfs::audit_image_file(path + ".missing");
    check(has_code(missing, reiserfs::DiagnosticCode::IoError),
          "missing file must report IoError");
}

} // namespace

int main() {
    test_valid_image();
    test_internal_key_order();
    test_cycle();
    test_leaf_overlap();
    test_leaf_item_bounds_and_free_space();
    test_leaf_key_parent_bound();
    test_cross_object_duplicate();
    test_indirect_reserved_and_free();
    test_child_out_of_range();
    test_superblock_validation();
    test_node_level_and_read_bounds();
    test_journal_validation();
    test_tree_node_marked_free();
    test_file_reader();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all reiserfs audit tests passed\n";
    return 0;
}
