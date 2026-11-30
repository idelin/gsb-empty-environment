#include "ext4_extent_tree.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

void check_ok(const ext4::Status& status, int line) {
    if (!status.ok()) {
        std::cerr << "FAIL line " << line << ": " << status.message << '\n';
        ++failures;
    }
}

#define CHECK_OK(expression) check_ok((expression), __LINE__)

void check_tree(const ext4::ExtentTree& tree, int line) {
    std::string error;
    const ext4::Status status = tree.validate(&error);
    if (!status.ok()) {
        std::cerr << "FAIL line " << line << ": invariant: " << error << '\n';
        ++failures;
    }
}

#define CHECK_TREE(tree) check_tree((tree), __LINE__)

void test_disk_layout_codecs() {
    ext4::ext4_extent_header header;
    header.eh_entries = 2;
    header.eh_max = 4;
    header.eh_depth = 1;
    header.eh_generation = 0x11223344U;
    const auto header_raw = ext4::encode_extent_header(header);
    CHECK(header_raw[0] == 0x0AU);
    CHECK(header_raw[1] == 0xF3U);
    CHECK(header_raw[2] == 0x02U);
    CHECK(header_raw[4] == 0x04U);
    CHECK(header_raw[6] == 0x01U);
    CHECK(header_raw[8] == 0x44U);
    CHECK(header_raw[11] == 0x11U);

    ext4::ext4_extent_header decoded_header;
    CHECK(ext4::decode_extent_header(header_raw.data(), header_raw.size(),
                                     decoded_header));
    CHECK(decoded_header.eh_magic == ext4::kExtentMagic);
    CHECK(decoded_header.eh_entries == 2U);
    CHECK(decoded_header.eh_max == 4U);
    CHECK(decoded_header.eh_depth == 1U);
    CHECK(decoded_header.eh_generation == 0x11223344U);

    const ext4::ExtentIndex high_index{0x01020304U, 0x0000ABCD00000005ULL};
    const auto index_raw = ext4::encode_extent_index(high_index);
    CHECK(index_raw[0] == 0x04U);
    CHECK(index_raw[4] == 0x05U);
    CHECK(index_raw[6] == 0xCDU);
    CHECK(index_raw[7] == 0xABU);
    CHECK(index_raw[8] == 0x00U);
    CHECK(index_raw[9] == 0x00U);
    ext4::ExtentIndex decoded_index;
    CHECK(ext4::decode_extent_index(index_raw.data(), index_raw.size(),
                                    decoded_index));
    CHECK(decoded_index.logical_block == high_index.logical_block);
    CHECK(decoded_index.leaf_block == high_index.leaf_block);

    const ext4::Extent unwritten{7, 0x0000123400000005ULL, 3, true};
    const auto extent_raw = ext4::encode_extent(unwritten);
    CHECK(extent_raw[0] == 0x07U);
    CHECK(extent_raw[4] == 0x03U);
    CHECK(extent_raw[5] == 0x80U);
    CHECK(extent_raw[6] == 0x34U);
    CHECK(extent_raw[7] == 0x12U);
    CHECK(extent_raw[8] == 0x05U);
    ext4::Extent decoded_extent;
    CHECK(ext4::decode_extent(extent_raw.data(), extent_raw.size(),
                              decoded_extent));
    CHECK(decoded_extent == unwritten);

    const ext4::Extent maximum_initialized{
        0, 0x0000000000000100ULL, ext4::kInitializedMaxLength, false};
    const auto initialized_raw = ext4::encode_extent(maximum_initialized);
    CHECK(initialized_raw[4] == 0x00U);
    CHECK(initialized_raw[5] == 0x80U);
    CHECK(ext4::decode_extent(initialized_raw.data(), initialized_raw.size(),
                              decoded_extent));
    CHECK(!decoded_extent.unwritten);
    CHECK(decoded_extent.length == ext4::kInitializedMaxLength);

    const ext4::Extent maximum_unwritten{
        0, 0x0000000000000200ULL, ext4::kUnwrittenMaxLength, true};
    const auto unwritten_raw = ext4::encode_extent(maximum_unwritten);
    CHECK(unwritten_raw[4] == 0xFFU);
    CHECK(unwritten_raw[5] == 0xFFU);
    CHECK(ext4::decode_extent(unwritten_raw.data(), unwritten_raw.size(),
                              decoded_extent));
    CHECK(decoded_extent.unwritten);
    CHECK(decoded_extent.length == ext4::kUnwrittenMaxLength);

    bool rejected_zero_length = false;
    const std::array<std::uint8_t, 12> zero_length{
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    if (!ext4::decode_extent(zero_length.data(), zero_length.size(),
                             decoded_extent)) {
        rejected_zero_length = true;
    }
    CHECK(rejected_zero_length);

    bool rejected_unwritten_32768 = false;
    try {
        const ext4::Extent invalid{
            0, 0x100, ext4::kInitializedMaxLength, true};
        static_cast<void>(ext4::encode_extent(invalid));
    } catch (const std::invalid_argument&) {
        rejected_unwritten_32768 = true;
    }
    CHECK(rejected_unwritten_32768);
}

void test_high_physical_address_and_triple_split() {
    ext4::ExtentTree tree;
    const std::uint64_t physical = 0x0000123400001000ULL;
    CHECK_OK(tree.preallocate(100, 10, physical));
    CHECK_TREE(tree);

    const auto found = tree.lookup(107);
    CHECK(found.has_value());
    if (found.has_value()) {
        CHECK(found->physical_block == physical);
        CHECK(found->unwritten);
    }

    std::uint64_t converted = 0;
    CHECK_OK(tree.initialize(103, 3, &converted));
    CHECK(converted == 3U);
    CHECK_TREE(tree);
    CHECK(tree.all_extents().size() == 3U);

    const auto& split = tree.all_extents();
    CHECK(split[0] == (ext4::Extent{100, physical, 3, true}));
    CHECK(split[1] == (ext4::Extent{103, physical + 3U, 3, false}));
    CHECK(split[2] == (ext4::Extent{106, physical + 6U, 4, true}));

    CHECK_OK(tree.initialize(100, 3, &converted));
    CHECK(converted == 3U);
    CHECK(tree.all_extents().size() == 2U);
    CHECK(tree.all_extents()[0] ==
          (ext4::Extent{100, physical, 6, false}));
    CHECK(tree.all_extents()[1] ==
          (ext4::Extent{106, physical + 6U, 4, true}));
    CHECK_TREE(tree);

    CHECK_OK(tree.initialize(106, 4, &converted));
    CHECK(converted == 4U);
    CHECK(tree.all_extents().size() == 1U);
    CHECK(tree.all_extents()[0] ==
          (ext4::Extent{100, physical, 10, false}));
    CHECK_TREE(tree);

    const auto range = tree.lookup_range(101, 5);
    CHECK(range.size() == 1U);
    if (range.size() == 1U) {
        CHECK(range[0].logical_block == 101U);
        CHECK(range[0].physical_block == physical + 1U);
        CHECK(range[0].length == 5U);
    }

    ext4::ExtentTree adjacent;
    CHECK_OK(adjacent.preallocate(0, 5, 5000));
    CHECK_OK(adjacent.preallocate(5, 3, 5005));
    CHECK(adjacent.all_extents().size() == 1U);
    CHECK(adjacent.all_extents()[0] ==
          (ext4::Extent{0, 5000, 8, true}));

    ext4::ExtentTree limit_tree;
    CHECK_OK(limit_tree.preallocate(0, ext4::kUnwrittenMaxLength, 6000));
    CHECK_OK(limit_tree.preallocate(ext4::kUnwrittenMaxLength, 1, 6000U +
                                    ext4::kUnwrittenMaxLength));
    CHECK(limit_tree.all_extents().size() == 2U);
    CHECK_OK(limit_tree.initialize(0, ext4::kUnwrittenMaxLength, &converted));
    CHECK(limit_tree.all_extents().size() == 2U);
    CHECK_OK(limit_tree.initialize(ext4::kUnwrittenMaxLength, 1, &converted));
    CHECK(limit_tree.all_extents().size() == 1U);
    CHECK(limit_tree.all_extents()[0].length ==
          ext4::kInitializedMaxLength);
    CHECK(!limit_tree.all_extents()[0].unwritten);
    CHECK_TREE(limit_tree);
}

void test_root_split_and_height_growth() {
    std::uint64_t next_metadata = 0x0000567800000000ULL;
    ext4::ExtentTree tree(ext4::ExtentTree::Config{
        4096,
        [&next_metadata]() {
            const std::uint64_t result = next_metadata;
            ++next_metadata;
            return result;
        },
        [](std::uint64_t) {}});

    for (std::uint32_t item = 0; item < 4U; ++item) {
        CHECK_OK(tree.preallocate(item * 10U, 2U,
                                  0x0000100000000000ULL +
                                      static_cast<std::uint64_t>(item) * 20U));
        CHECK(tree.depth() == 0U);
    }
    CHECK_TREE(tree);

    CHECK_OK(tree.preallocate(40U, 2U, 0x0000100000000050ULL));
    CHECK(tree.depth() == 1U);
    CHECK(tree.root_header().eh_max == ext4::kRootMaxEntries);
    CHECK(tree.root_header().eh_entries == 2U);
    CHECK(tree.external_max_entries() == 340U);
    CHECK_TREE(tree);

    const auto nodes = tree.snapshot_nodes();
    CHECK(nodes.size() == 3U);
    bool saw_root = false;
    std::uint32_t previous_key = 0;
    bool have_previous = false;
    for (const auto& node : nodes) {
        if (node.root) {
            saw_root = true;
            CHECK(node.depth == 1U);
            CHECK(node.max == ext4::kRootMaxEntries);
            CHECK(node.indexes.size() == 2U);
            for (const auto& index : node.indexes) {
                CHECK(index.leaf_block >= 0x0000567800000000ULL);
                if (have_previous) {
                    CHECK(previous_key < index.logical_block);
                }
                previous_key = index.logical_block;
                have_previous = true;
            }
        } else {
            CHECK(node.depth == 0U);
            CHECK(node.max == 340U);
            CHECK(!node.extents.empty());
        }
    }
    CHECK(saw_root);

    ext4::ExtentTree small_blocks(ext4::ExtentTree::Config{60, {}, {}});
    for (std::uint32_t item = 0; item < 17U; ++item) {
        CHECK_OK(small_blocks.preallocate(
            item * 4U, 1U, 10000U + static_cast<std::uint64_t>(item) * 4U));
    }
    CHECK(small_blocks.external_max_entries() == 4U);
    CHECK(small_blocks.depth() == 2U);
    CHECK_TREE(small_blocks);
}

void test_cross_leaf_punch() {
    ext4::ExtentTree tree(ext4::ExtentTree::Config{60, {}, {}});
    const std::uint64_t physical_base = 0x0000ABC000001000ULL;
    for (std::uint32_t item = 0; item < 16U; ++item) {
        CHECK_OK(tree.preallocate(
            item * 10U, 2U,
            physical_base + static_cast<std::uint64_t>(item) * 20U));
    }
    CHECK(tree.depth() == 1U);
    CHECK(tree.external_blocks().size() == 4U);
    CHECK_TREE(tree);

    const ext4::ExtentTree::PunchResult punched = tree.punch_hole(8U, 45U);
    CHECK_OK(punched.status);
    CHECK(punched.released.size() == 5U);
    CHECK(punched.released_block_count() == 10U);
    CHECK(punched.released[0] ==
          (ext4::PhysicalRange{physical_base + 20U, 2U}));
    CHECK(punched.released[4] ==
          (ext4::PhysicalRange{physical_base + 100U, 2U}));
    CHECK(tree.all_extents().size() == 11U);
    CHECK(tree.depth() == 1U);
    CHECK(tree.external_blocks().size() == 3U);
    CHECK(!tree.lookup(15U).has_value());
    CHECK(!tree.lookup(50U).has_value());
    const auto survivor = tree.lookup(60U);
    CHECK(survivor.has_value());
    if (survivor.has_value()) {
        CHECK(survivor->physical_block == physical_base + 120U);
    }
    CHECK_TREE(tree);

    const ext4::ExtentTree::PunchResult everything =
        tree.punch_hole(0U, 200U);
    CHECK_OK(everything.status);
    CHECK(tree.all_extents().empty());
    CHECK(tree.depth() == 0U);
    CHECK(tree.external_blocks().empty());
    CHECK(tree.root_header().eh_entries == 0U);
    CHECK_TREE(tree);
}

void test_inode_round_trip_with_high_index() {
    std::uint64_t next_metadata = 0x0000567800000100ULL;
    ext4::ExtentTree tree(ext4::ExtentTree::Config{
        4096,
        [&next_metadata]() {
            const std::uint64_t result = next_metadata;
            ++next_metadata;
            return result;
        },
        [](std::uint64_t) {}});

    for (std::uint32_t item = 0; item < 6U; ++item) {
        CHECK_OK(tree.preallocate(
            100U + item * 7U, 3U,
            0x0000FEDC00000000ULL + static_cast<std::uint64_t>(item) * 11U));
    }
    CHECK(tree.depth() == 1U);
    CHECK_TREE(tree);

    const auto inode = tree.inode_block();
    ext4::ExtentIndex first_index;
    CHECK(ext4::decode_extent_index(inode.data() + ext4::kExtentHeaderSize,
                                    ext4::kInodeBlockSize -
                                        ext4::kExtentHeaderSize,
                                    first_index));
    CHECK((first_index.leaf_block >> 32U) != 0U);

    std::map<std::uint64_t, std::vector<std::uint8_t>> images;
    for (const auto& image : tree.external_blocks()) {
        images.emplace(image.block, image.data);
    }
    CHECK(images.size() == 2U);

    const auto reader = [&images](std::uint64_t block) {
        const auto found = images.find(block);
        if (found == images.end()) {
            return std::vector<std::uint8_t>{};
        }
        return found->second;
    };

    ext4::ExtentTree loaded(ext4::ExtentTree::Config{4096, {}, {}});
    CHECK_OK(loaded.load_inode_block(inode, reader));
    CHECK(loaded.depth() == 1U);
    CHECK(loaded.all_extents() == tree.all_extents());
    CHECK_TREE(loaded);
}

void test_extreme_blocks_and_empty_round_trip() {
    constexpr std::uint32_t last_logical =
        std::numeric_limits<std::uint32_t>::max();
    constexpr std::uint64_t last_physical = ext4::kMaxPhysicalBlock;

    ext4::ExtentTree tree;
    CHECK_OK(tree.preallocate(last_logical, 1U, last_physical));
    const auto found = tree.lookup(last_logical);
    CHECK(found.has_value());
    if (found.has_value()) {
        CHECK(found->physical_block == last_physical);
        CHECK(found->length == 1U);
    }
    const auto encoded =
        ext4::encode_extent(ext4::Extent{last_logical, last_physical, 1, false});
    CHECK(encoded[6] == 0xFFU);
    CHECK(encoded[7] == 0xFFU);
    CHECK(encoded[8] == 0xFFU);
    CHECK(encoded[11] == 0xFFU);
    CHECK(!tree.preallocate(last_logical, 2U, 1U).ok());
    CHECK(!tree.preallocate(0U, 1U, ext4::kMaxPhysicalBlock + 1U).ok());

    const auto punched = tree.punch_hole(last_logical, 1U);
    CHECK_OK(punched.status);
    CHECK((punched.released ==
           std::vector<ext4::PhysicalRange>{{last_physical, 1U}}));
    CHECK(tree.all_extents().empty());
    CHECK_TREE(tree);

    ext4::ExtentTree loaded;
    const auto reader = [](std::uint64_t) {
        return std::vector<std::uint8_t>{};
    };
    CHECK_OK(loaded.load_inode_block(tree.inode_block(), reader));
    CHECK(loaded.depth() == 0U);
    CHECK(loaded.all_extents().empty());
    CHECK_TREE(loaded);
}

}  // namespace

int main() {
    test_disk_layout_codecs();
    test_high_physical_address_and_triple_split();
    test_root_split_and_height_growth();
    test_cross_leaf_punch();
    test_inode_round_trip_with_high_index();
    test_extreme_blocks_and_empty_round_trip();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all ext4 extent tree tests passed\n";
    return 0;
}
