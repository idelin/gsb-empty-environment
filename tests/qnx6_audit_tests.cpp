#include "qnx6_audit.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: "      \
                      << #condition << "\n";                                    \
            ++failures;                                                         \
        }                                                                       \
    } while (false)

void put16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>(value);
    p[1] = static_cast<std::uint8_t>(value >> 8);
}

void put32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value);
    p[1] = static_cast<std::uint8_t>(value >> 8);
    p[2] = static_cast<std::uint8_t>(value >> 16);
    p[3] = static_cast<std::uint8_t>(value >> 24);
}

void put64(std::uint8_t* p, std::uint64_t value) {
    put32(p, static_cast<std::uint32_t>(value));
    put32(p + 4, static_cast<std::uint32_t>(value >> 32));
}

std::uint64_t pow_u64(std::uint64_t base, unsigned exponent) {
    std::uint64_t result = 1;
    for (unsigned i = 0; i < exponent; ++i) {
        result *= base;
    }
    return result;
}

bool has_finding(const qnx6::AuditReport& report, qnx6::FindingCode code) {
    return std::any_of(report.findings.begin(), report.findings.end(),
                       [code](const qnx6::Finding& finding) {
                           return finding.code == code;
                       });
}

struct DirEntry {
    std::uint32_t inode = 0;
    std::string name;
    std::uint32_t long_slot = 0;
    bool long_form = false;
};

class ImageBuilder {
public:
    ImageBuilder(std::uint32_t blocksize, std::uint32_t blocks,
                 std::uint32_t inodes)
        : block_size(blocksize),
          num_blocks(blocks),
          num_inodes(inodes),
          image(kFirstData + static_cast<std::uint64_t>(blocksize) * blocks +
                qnx6::kSuperblockReserve),
          inode_entries(inodes) {
        for (auto& inode : inode_entries) {
            std::memset(inode.data(), 0, inode.size());
        }
    }

    std::uint32_t alloc_block() {
        while (allocated.count(next_block) != 0) {
            ++next_block;
        }
        const std::uint32_t block = next_block++;
        if (block >= num_blocks) {
            std::cerr << "test image exhausted blocks\n";
            std::exit(2);
        }
        allocated.insert(block);
        return block;
    }

    std::uint8_t* block_ptr(std::uint32_t block) {
        return image.data() + kFirstData +
               static_cast<std::uint64_t>(block) * block_size;
    }

    void fill_holes(std::uint32_t block) {
        std::memset(block_ptr(block), 0xFF, block_size);
    }

    void set_ptr(std::uint32_t block, std::uint32_t index,
                 std::uint32_t value) {
        put32(block_ptr(block) + index * 4, value);
    }

    qnx6::RootNode make_tree(
        std::uint8_t levels,
        const std::vector<std::pair<std::uint64_t, std::uint32_t>>& leaves) {
        qnx6::RootNode root{};
        root.levels = levels;
        std::fill(std::begin(root.ptr), std::end(root.ptr), qnx6::kHole);
        const std::uint32_t ptrs = block_size / 4;
        if (levels == 0) {
            for (const auto& leaf : leaves) {
                if (leaf.first >= 16) {
                    std::cerr << "direct tree index too large\n";
                    std::exit(2);
                }
                root.ptr[leaf.first] = leaf.second;
            }
            return root;
        }

        std::map<std::vector<std::uint32_t>, std::uint32_t> nodes;
        for (const auto& leaf : leaves) {
            std::vector<std::uint32_t> slots(levels + 1);
            std::uint64_t remaining = leaf.first;
            for (unsigned depth = 0; depth < levels; ++depth) {
                const std::uint64_t capacity =
                    pow_u64(ptrs, levels - depth);
                slots[depth] = static_cast<std::uint32_t>(remaining / capacity);
                remaining %= capacity;
            }
            slots[levels] = static_cast<std::uint32_t>(remaining);

            std::vector<std::uint32_t> prefix;
            std::uint32_t previous = 0;
            for (unsigned depth = 0; depth < levels; ++depth) {
                prefix.push_back(slots[depth]);
                auto it = nodes.find(prefix);
                std::uint32_t current = 0;
                if (it == nodes.end()) {
                    current = alloc_block();
                    fill_holes(current);
                    nodes.emplace(prefix, current);
                    if (depth == 0) {
                        root.ptr[slots[0]] = current;
                    } else {
                        set_ptr(previous, slots[depth], current);
                    }
                } else {
                    current = it->second;
                }
                previous = current;
            }
            set_ptr(previous, slots[levels], leaf.second);
        }
        return root;
    }

    void set_inode(std::uint32_t index, std::uint8_t status,
                   std::uint16_t mode, std::uint64_t size, std::uint8_t levels,
                   const std::vector<std::uint32_t>& pointers) {
        if (index == 0 || index > num_inodes) {
            std::cerr << "invalid test inode number\n";
            std::exit(2);
        }
        auto& raw = inode_entries.at(index - 1);
        std::memset(raw.data(), 0, raw.size());
        put64(raw.data(), size);
        put16(raw.data() + 32, mode);
        for (std::size_t i = 0; i < 16; ++i) {
            put32(raw.data() + 36 + i * 4, qnx6::kHole);
        }
        for (std::size_t i = 0; i < pointers.size() && i < 16; ++i) {
            put32(raw.data() + 36 + i * 4, pointers[i]);
        }
        raw[100] = levels;
        raw[101] = status;
    }

    qnx6::RootNode build_inode_tree(std::uint8_t levels) {
        const std::uint64_t bytes =
            static_cast<std::uint64_t>(num_inodes) * qnx6::kInodeSize;
        const std::uint64_t leaf_count =
            (bytes + block_size - 1) / block_size;
        std::vector<std::pair<std::uint64_t, std::uint32_t>> leaves;
        for (std::uint64_t leaf = 0; leaf < leaf_count; ++leaf) {
            const std::uint32_t block = alloc_block();
            std::uint8_t* raw = block_ptr(block);
            std::memset(raw, 0, block_size);
            const std::uint64_t start = leaf * block_size;
            const std::uint64_t count =
                std::min<std::uint64_t>(block_size, bytes - start);
            std::memcpy(raw, reinterpret_cast<const std::uint8_t*>(
                                 inode_entries.data()) +
                                start,
                        static_cast<std::size_t>(count));
            leaves.emplace_back(leaf, block);
        }
        qnx6::RootNode root = make_tree(levels, leaves);
        root.size = bytes;
        return root;
    }

    std::uint32_t write_data(const std::vector<std::uint8_t>& data) {
        const std::uint32_t block = alloc_block();
        std::uint8_t* raw = block_ptr(block);
        std::memset(raw, 0, block_size);
        std::memcpy(raw, data.data(), std::min<std::size_t>(data.size(), block_size));
        return block;
    }

    std::uint32_t write_directory(const std::vector<DirEntry>& entries) {
        std::vector<std::uint8_t> data(entries.size() * qnx6::kDirectoryEntrySize,
                                       0);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            std::uint8_t* raw = data.data() + i * qnx6::kDirectoryEntrySize;
            const DirEntry& entry = entries[i];
            put32(raw, entry.inode);
            if (entry.long_form) {
                raw[4] = 0xFF;
                put32(raw + 8, entry.long_slot);
            } else {
                raw[4] = static_cast<std::uint8_t>(entry.name.size());
                std::memcpy(raw + 5, entry.name.data(),
                            std::min<std::size_t>(entry.name.size(),
                                                 qnx6::kShortNameMax));
            }
        }
        return write_data(data);
    }

    qnx6::RootNode build_bitmap_tree() {
        const std::uint64_t bytes =
            (static_cast<std::uint64_t>(num_blocks) + 7) / 8;
        const std::uint32_t block = alloc_block();
        bitmap_block = block;
        std::uint8_t* raw = block_ptr(block);
        std::memset(raw, 0, block_size);
        for (std::uint32_t used : allocated) {
            raw[used / 8] |= static_cast<std::uint8_t>(1u << (used % 8));
        }
        qnx6::RootNode root = make_tree(0, {{0, block}});
        root.size = bytes;
        return root;
    }

    void clear_bitmap_bit(std::uint32_t block) {
        block_ptr(bitmap_block)[block / 8] &=
            static_cast<std::uint8_t>(~(1u << (block % 8)));
    }

    void write_superblock(std::uint64_t offset, std::uint64_t serial,
                          const qnx6::RootNode& inode_root,
                          const qnx6::RootNode& bitmap_root,
                          const qnx6::RootNode& longfile_root) {
        std::array<std::uint8_t, qnx6::kSuperblockSize> raw{};
        put32(raw.data(), qnx6::kSuperblockMagic);
        put64(raw.data() + 8, serial);
        put32(raw.data() + 16, 0x60000000u);
        put32(raw.data() + 20, 0x60000000u);
        put16(raw.data() + 28, 1);
        put16(raw.data() + 30, 0);
        put32(raw.data() + 48, block_size);
        put32(raw.data() + 52, num_inodes);
        put32(raw.data() + 56, num_inodes);
        put32(raw.data() + 60, num_blocks);
        put32(raw.data() + 64, num_blocks);

        auto write_root = [](std::uint8_t* out, const qnx6::RootNode& root) {
            put64(out, root.size);
            for (std::size_t i = 0; i < 16; ++i) {
                put32(out + 8 + i * 4, root.ptr[i]);
            }
            out[72] = root.levels;
            out[73] = root.mode;
        };
        write_root(raw.data() + 72, inode_root);
        write_root(raw.data() + 152, bitmap_root);
        write_root(raw.data() + 232, longfile_root);
        const std::uint32_t checksum =
            qnx6::crc32_be(raw.data() + 8, 504);
        put32(raw.data() + 4, checksum);
        std::memcpy(image.data() + offset, raw.data(), raw.size());
    }

    void write_superblocks(std::uint64_t primary_serial,
                           std::uint64_t backup_serial,
                           const qnx6::RootNode& inode_root,
                           const qnx6::RootNode& bitmap_root,
                           const qnx6::RootNode& longfile_root) {
        write_superblock(qnx6::kPrimarySuperblockOffset, primary_serial,
                         inode_root, bitmap_root, longfile_root);
        write_superblock(backup_offset(), backup_serial, inode_root,
                         bitmap_root, longfile_root);
    }

    std::uint64_t backup_offset() const {
        return image.size() - qnx6::kSuperblockReserve;
    }

    static constexpr std::uint64_t kFirstData = qnx6::kFirstDataOffset;

    std::uint32_t block_size;
    std::uint32_t num_blocks;
    std::uint32_t num_inodes;
    std::vector<std::uint8_t> image;
    std::vector<std::array<std::uint8_t, qnx6::kInodeSize>> inode_entries;
    std::set<std::uint32_t> allocated;
    std::uint32_t next_block = 1;
    std::uint32_t bitmap_block = 0;
};

qnx6::RootNode empty_root() {
    qnx6::RootNode root{};
    std::fill(std::begin(root.ptr), std::end(root.ptr), qnx6::kHole);
    return root;
}

void test_serial_selection_and_crc_fallback() {
    ImageBuilder builder(512, 128, 4);
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 0, 0, {});
    const std::uint32_t data = builder.alloc_block();
    std::memset(builder.block_ptr(data), 0x5A, builder.block_size);
    builder.set_inode(2, qnx6::kInodeNormal, 0100644u, builder.block_size, 0,
                      {data});
    const qnx6::RootNode inodes = builder.build_inode_tree(3);
    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    const qnx6::RootNode longfile = empty_root();

    builder.write_superblocks(41, 42, inodes, bitmap, longfile);
    qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(report.ok());
    CHECK(report.selected.has_value());
    CHECK(report.selected->serial == 42);

    builder.write_superblocks(42, 41, inodes, bitmap, longfile);
    builder.image[qnx6::kPrimarySuperblockOffset + 500] ^= 0x80;
    report = qnx6::audit_image(builder.image);
    CHECK(report.ok());
    CHECK(report.selected.has_value());
    CHECK(report.selected->serial == 41);
    CHECK(has_finding(report, qnx6::FindingCode::superblock_bad_checksum));

    builder.write_superblocks(41, 42, inodes, bitmap, longfile);
    builder.image[builder.backup_offset() + 500] ^= 0x80;
    report = qnx6::audit_image(builder.image);
    CHECK(report.ok());
    CHECK(report.selected.has_value());
    CHECK(report.selected->serial == 41);
    CHECK(has_finding(report, qnx6::FindingCode::superblock_bad_checksum));

    builder.image[qnx6::kPrimarySuperblockOffset + 500] ^= 0x40;
    report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(!report.selected.has_value());
    CHECK(has_finding(report, qnx6::FindingCode::no_valid_superblock));
}

void test_ambiguous_serial_tie() {
    ImageBuilder builder(512, 128, 4);
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 0, 0, {});
    const qnx6::RootNode inodes = builder.build_inode_tree(0);
    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    qnx6::RootNode longfile_a = empty_root();
    qnx6::RootNode longfile_b = empty_root();
    longfile_b.size = 123;
    builder.write_superblock(qnx6::kPrimarySuperblockOffset, 50, inodes,
                             bitmap, longfile_a);
    builder.write_superblock(builder.backup_offset(), 50, inodes, bitmap,
                             longfile_b);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(has_finding(report, qnx6::FindingCode::superblock_serial_tie));
}

void test_level_three_tree_and_allocated_file_block() {
    ImageBuilder builder(512, 128, 4);
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 0, 0, {});
    const std::uint32_t data = builder.alloc_block();
    std::memset(builder.block_ptr(data), 0x31, builder.block_size);
    builder.set_inode(2, qnx6::kInodeNormal, 0100644u, builder.block_size, 0,
                      {data});
    const qnx6::RootNode inodes = builder.build_inode_tree(3);
    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    const qnx6::RootNode longfile = empty_root();
    builder.write_superblocks(7, 8, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(report.ok());
    CHECK(report.selected.has_value());
    CHECK(report.selected->inodes.levels == 3);
    CHECK(report.active_inodes == 2);
    CHECK(!has_finding(report, qnx6::FindingCode::tree_cycle));
    CHECK(!has_finding(report, qnx6::FindingCode::tree_block_reused));
}

void test_indirect_self_cycle() {
    ImageBuilder builder(512, 128, 4);
    const std::uint32_t loop = builder.alloc_block();
    builder.fill_holes(loop);
    builder.set_ptr(loop, 0, loop);

    qnx6::RootNode inodes = empty_root();
    inodes.size = 512;
    inodes.levels = 1;
    inodes.ptr[0] = loop;
    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    const qnx6::RootNode longfile = empty_root();
    builder.write_superblocks(1, 2, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(has_finding(report, qnx6::FindingCode::tree_cycle));
}

void test_cross_file_overlap() {
    ImageBuilder builder(512, 128, 3);
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 0, 0, {});
    const std::uint32_t shared = builder.alloc_block();
    std::memset(builder.block_ptr(shared), 0x66, builder.block_size);
    builder.set_inode(2, qnx6::kInodeNormal, 0100644u, builder.block_size, 0,
                      {shared});
    builder.set_inode(3, qnx6::kInodeNormal, 0100644u, builder.block_size, 0,
                      {shared});
    const qnx6::RootNode inodes = builder.build_inode_tree(0);
    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    const qnx6::RootNode longfile = empty_root();
    builder.write_superblocks(3, 4, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(has_finding(report, qnx6::FindingCode::block_cross_owner));
}

void test_metadata_cross_overlap() {
    ImageBuilder builder(512, 128, 4);
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 0, 0, {});
    const qnx6::RootNode inodes = builder.build_inode_tree(0);
    qnx6::RootNode bitmap = empty_root();
    bitmap.size = (builder.num_blocks + 7) / 8;
    bitmap.ptr[0] = inodes.ptr[0];
    const qnx6::RootNode longfile = empty_root();
    builder.write_superblocks(13, 14, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(has_finding(report, qnx6::FindingCode::block_cross_owner));
}

void test_valid_long_filename_slot() {
    ImageBuilder builder(512, 128, 4);
    const std::uint32_t directory_data = builder.write_directory(
        {{1, ".", 0, false},
         {1, "..", 0, false},
         {2, "", 0, true}});
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 3 * 32, 0,
                      {directory_data});
    builder.set_inode(2, qnx6::kInodeNormal, 0100644u, 0, 0, {});
    const qnx6::RootNode inodes = builder.build_inode_tree(0);

    const std::uint32_t long_data = builder.alloc_block();
    std::memset(builder.block_ptr(long_data), 0, builder.block_size);
    put16(builder.block_ptr(long_data), 5);
    std::memcpy(builder.block_ptr(long_data) + 2, "hello", 5);
    qnx6::RootNode longfile = empty_root();
    longfile.size = builder.block_size;
    longfile.ptr[0] = long_data;

    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    builder.write_superblocks(15, 16, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(report.ok());
}

void test_free_bitmap_reference() {
    ImageBuilder builder(512, 128, 4);
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 0, 0, {});
    const std::uint32_t data = builder.alloc_block();
    std::memset(builder.block_ptr(data), 0x77, builder.block_size);
    builder.set_inode(2, qnx6::kInodeNormal, 0100644u, builder.block_size, 0,
                      {data});
    const qnx6::RootNode inodes = builder.build_inode_tree(0);
    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    builder.clear_bitmap_bit(data);
    const qnx6::RootNode longfile = empty_root();
    builder.write_superblocks(5, 6, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(has_finding(report, qnx6::FindingCode::file_block_unallocated));
}

void test_out_of_range_long_filename_slot() {
    ImageBuilder builder(512, 128, 4);
    const std::uint32_t directory_data = builder.write_directory(
        {{1, ".", 0, false},
         {1, "..", 0, false},
         {2, "", 999, true}});
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 3 * 32, 0,
                      {directory_data});
    builder.set_inode(2, qnx6::kInodeNormal, 0100644u, 0, 0, {});
    const qnx6::RootNode inodes = builder.build_inode_tree(0);

    const std::uint32_t long_data = builder.alloc_block();
    std::memset(builder.block_ptr(long_data), 0, builder.block_size);
    put16(builder.block_ptr(long_data), 1);
    builder.block_ptr(long_data)[2] = 'x';
    qnx6::RootNode longfile = empty_root();
    longfile.size = builder.block_size;
    longfile.ptr[0] = long_data;

    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    builder.write_superblocks(9, 10, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(has_finding(report,
                      qnx6::FindingCode::long_filename_slot_out_of_range));
}

void test_directory_hardlink_cycle() {
    ImageBuilder builder(512, 128, 4);
    const std::uint32_t root_data = builder.write_directory(
        {{1, ".", 0, false}, {1, "..", 0, false}, {2, "a", 0, false}});
    const std::uint32_t a_data = builder.write_directory(
        {{2, ".", 0, false}, {1, "..", 0, false}, {3, "b", 0, false}});
    const std::uint32_t b_data = builder.write_directory(
        {{3, ".", 0, false}, {1, "..", 0, false}, {2, "a", 0, false}});
    builder.set_inode(1, qnx6::kInodeDirectory, 0040755u, 3 * 32, 0,
                      {root_data});
    builder.set_inode(2, qnx6::kInodeDirectory, 0040755u, 3 * 32, 0,
                      {a_data});
    builder.set_inode(3, qnx6::kInodeDirectory, 0040755u, 3 * 32, 0,
                      {b_data});
    const qnx6::RootNode inodes = builder.build_inode_tree(0);
    const qnx6::RootNode bitmap = builder.build_bitmap_tree();
    const qnx6::RootNode longfile = empty_root();
    builder.write_superblocks(11, 12, inodes, bitmap, longfile);

    const qnx6::AuditReport report = qnx6::audit_image(builder.image);
    CHECK(!report.ok());
    CHECK(has_finding(report, qnx6::FindingCode::directory_cycle));
}

}  // namespace

int main() {
    test_serial_selection_and_crc_fallback();
    test_ambiguous_serial_tie();
    test_level_three_tree_and_allocated_file_block();
    test_indirect_self_cycle();
    test_cross_file_overlap();
    test_metadata_cross_overlap();
    test_valid_long_filename_slot();
    test_free_bitmap_reference();
    test_out_of_range_long_filename_slot();
    test_directory_hardlink_cycle();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all qnx6 audit tests passed\n";
    return 0;
}
