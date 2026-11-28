// SPDX-License-Identifier: MIT
//
// Attack-scenario tests: data/intermediate tamper localization, padding
// poison, root pinning and FEC boundary audits.

#include <cstring>

#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace dmverity;
using dmverity::testutil::ImageSpec;
using dmverity::testutil::build_image;

namespace {

ParseResult parse_built(const dmverity::testutil::BuiltImage& image) {
    return parse_superblock(image.superblock.data(),
                            image.superblock.size());
}

}  // namespace

TEST_CASE("tamper/data-byte-localized-at-level-zero") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.hash_block_size = 512;  // 16 hashes per block
    spec.data_blocks = 5000;
    auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    const std::uint64_t victim_block = 123;
    const std::uint32_t victim_byte = 37;
    const std::size_t offset =
        static_cast<std::size_t>(
            victim_block *
            static_cast<std::uint64_t>(spec.data_block_size)) +
        victim_byte;
    image.data[offset] ^= 0x01;

    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK_EQ(error.code, ErrorCode::HashBlockMismatch);
    CHECK_EQ(error.location.level, 0);
    CHECK_EQ(error.location.tree_block, victim_block / 16);
    CHECK_EQ(error.location.slot_index, victim_block % 16);
    CHECK_EQ(error.location.child_block, victim_block);

    DmvError path_error = verify_block_path(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(),
        victim_block, image.root);
    CHECK_EQ(path_error.code, ErrorCode::HashBlockMismatch);
    CHECK_EQ(path_error.location.level, 0);
    CHECK_EQ(path_error.location.child_block, victim_block);

    // An untouched block still passes its independent logarithmic path.
    DmvError clean_path = verify_block_path(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(),
        victim_block + 1, image.root);
    CHECK(!clean_path);
}

TEST_CASE("tamper/intermediate-tree-node-localized") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.hash_block_size = 512;
    spec.data_blocks = 5000;  // levels: 5000 -> 313 -> 20 -> 2 -> 1
    auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    const std::uint64_t level1_offset =
        parsed.geometry.blocks_per_level[0] *
        static_cast<std::uint64_t>(spec.hash_block_size);
    const std::uint64_t target_tree_block = 1;
    const std::uint64_t target_slot = 5;
    const std::size_t corrupt_offset =
        static_cast<std::size_t>(
            level1_offset +
            target_tree_block *
                static_cast<std::uint64_t>(spec.hash_block_size) +
            target_slot * 32 + 9);
    image.hash[corrupt_offset] ^= 0x80;

    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK_EQ(error.code, ErrorCode::HashBlockMismatch);
    CHECK_EQ(error.location.level, 1);
    CHECK_EQ(error.location.tree_block, target_tree_block);
    CHECK_EQ(error.location.slot_index, target_slot);
    CHECK_EQ(error.location.byte_offset, target_slot * 32 + 9);
    CHECK_EQ(error.location.child_block,
             target_tree_block * parsed.geometry.hashes_per_block +
                 target_slot);

    // Level-1 block 1 / slot 5 covers level-0 tree block 21, which in turn
    // covers data blocks [336, 351]. Any of those traverses the tampered node.
    const std::uint64_t corrupted_level0_block =
        target_tree_block * parsed.geometry.hashes_per_block + target_slot;
    const std::uint64_t affected_data_block =
        corrupted_level0_block * parsed.geometry.hashes_per_block;
    DmvError path_error = verify_block_path(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(),
        affected_data_block, image.root);
    CHECK_EQ(path_error.code, ErrorCode::HashBlockMismatch);
    CHECK_EQ(path_error.location.level, 1);
    CHECK_EQ(path_error.location.tree_block, target_tree_block);
    CHECK_EQ(path_error.location.slot_index, target_slot);
}

TEST_CASE("tamper/padding-poison-detected") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.hash_block_size = 512;
    spec.data_blocks = 20;  // Level 0 needs 2 blocks; block 1 uses 4 slots.
    auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    const std::size_t poison_offset =
        static_cast<std::size_t>(
            1 * static_cast<std::uint64_t>(spec.hash_block_size) +
            7 * 32);
    image.hash[poison_offset] = 0xDE;

    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK_EQ(error.code, ErrorCode::PaddingPoison);
    CHECK_EQ(error.location.level, 0);
    CHECK_EQ(error.location.tree_block, static_cast<std::uint64_t>(1));
    CHECK_EQ(error.location.byte_offset,
             static_cast<std::uint64_t>(7 * 32));

    // Single-block path touching the poisoned last block also catches it.
    DmvError path_error = verify_block_path(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), 19,
        image.root);
    CHECK_EQ(path_error.code, ErrorCode::PaddingPoison);
}

TEST_CASE("tamper/root-digest-mismatch-detected") {
    ImageSpec spec;
    spec.data_blocks = 9;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    std::vector<std::uint8_t> wrong_root = image.root;
    wrong_root[0] ^= 0x01;
    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), wrong_root);
    CHECK_EQ(error.code, ErrorCode::RootDigestMismatch);

    std::vector<std::uint8_t> bad_length(16, 0);
    DmvError length_error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), bad_length);
    CHECK_EQ(length_error.code, ErrorCode::InvalidRootDigest);
}

TEST_CASE("tamper/block-index-out-of-range") {
    ImageSpec spec;
    spec.data_blocks = 10;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    DmvError error = verify_block_path(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), 10,
        image.root);
    CHECK_EQ(error.code, ErrorCode::BlockIndexOutOfRange);
}

TEST_CASE("fec/disabled-is-valid") {
    ImageSpec spec;
    spec.data_blocks = 32;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    FecParameters fec;  // All zero -> disabled.
    DmvError error = audit_fec_parameters(
        fec, parsed.geometry, parsed.superblock.data_block_size,
        parsed.superblock.hash_block_size, parsed.superblock.data_blocks);
    CHECK(!error);
}

TEST_CASE("fec/valid-layout-past-hash-region") {
    ImageSpec spec;
    spec.data_blocks = 100;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);
    const std::uint64_t covered =
        parsed.superblock.data_blocks +
        parsed.geometry.total_hash_blocks;  // Equal block sizes here.

    FecParameters fec;
    fec.fec_start = covered;
    fec.fec_roots = 8;
    fec.fec_blocks = (covered + fec.fec_roots - 1) / fec.fec_roots;
    DmvError error = audit_fec_parameters(
        fec, parsed.geometry, parsed.superblock.data_block_size,
        parsed.superblock.hash_block_size, parsed.superblock.data_blocks);
    CHECK(!error);
}

TEST_CASE("fec/roots-out-of-range-rejected") {
    ImageSpec spec;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    for (std::uint32_t roots : {0u, 1u, 25u, 255u}) {
        FecParameters fec;
        fec.fec_blocks = 4;
        fec.fec_roots = roots;
        fec.fec_start = UINT64_MAX / 2;
        DmvError error = audit_fec_parameters(
            fec, parsed.geometry, parsed.superblock.data_block_size,
            parsed.superblock.hash_block_size,
            parsed.superblock.data_blocks);
        CHECK_EQ(error.code, ErrorCode::InvalidFecParameter);
    }
}

TEST_CASE("fec/overlap-with-protected-region-rejected") {
    ImageSpec spec;
    spec.data_blocks = 100;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    FecParameters fec;
    fec.fec_roots = 10;
    fec.fec_blocks = 20;
    fec.fec_start = 50;  // Inside the data region.
    DmvError error = audit_fec_parameters(
        fec, parsed.geometry, parsed.superblock.data_block_size,
        parsed.superblock.hash_block_size, parsed.superblock.data_blocks);
    CHECK_EQ(error.code, ErrorCode::FecRegionOverlap);
}

TEST_CASE("fec/overflow-and-insufficient-coverage-rejected") {
    ImageSpec spec;
    spec.data_blocks = 100;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    FecParameters overflow;
    overflow.fec_roots = 24;
    overflow.fec_start = UINT64_MAX - 4;
    overflow.fec_blocks = 10;
    DmvError overflow_error = audit_fec_parameters(
        overflow, parsed.geometry, parsed.superblock.data_block_size,
        parsed.superblock.hash_block_size, parsed.superblock.data_blocks);
    CHECK(overflow_error.code == ErrorCode::FecRegionOverflow ||
          overflow_error.code == ErrorCode::FecRegionOverlap);

    FecParameters weak;
    const std::uint64_t covered =
        parsed.superblock.data_blocks +
        parsed.geometry.total_hash_blocks;
    weak.fec_start = covered;
    weak.fec_roots = 2;
    weak.fec_blocks = 1;  // 1 * 2 < covered
    DmvError weak_error = audit_fec_parameters(
        weak, parsed.geometry, parsed.superblock.data_block_size,
        parsed.superblock.hash_block_size, parsed.superblock.data_blocks);
    CHECK_EQ(weak_error.code, ErrorCode::InvalidFecParameter);
}

TEST_CASE("fec/misaligned-hash-area-rejected") {
    // data_block_size=512, hash_block_size=4096 with an odd hash block count
    // leaves a hash area that is still 512-aligned; force the unaligned case
    // via a synthetic geometry where total hash blocks would not divide.
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.data_block_size = 4096;
    spec.hash_block_size = 512;  // Smaller than data block: hash area length
    spec.data_blocks = 5;        // in 4096-units is not integral.
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    FecParameters fec;
    fec.fec_roots = 8;
    fec.fec_blocks = 64;
    fec.fec_start = parsed.superblock.data_blocks + 1024;
    DmvError error = audit_fec_parameters(
        fec, parsed.geometry, parsed.superblock.data_block_size,
        parsed.superblock.hash_block_size, parsed.superblock.data_blocks);
    CHECK_EQ(error.code, ErrorCode::InvalidFecParameter);
}

TEST_CASE("fec/disabled-with-nonzero-fields-rejected") {
    ImageSpec spec;
    spec.data_blocks = 10;
    const auto image = build_image(spec);
    const ParseResult parsed = parse_built(image);

    FecParameters fec;
    fec.fec_blocks = 0;
    fec.fec_roots = 4;  // Inconsistent with disabled FEC.
    DmvError error = audit_fec_parameters(
        fec, parsed.geometry, parsed.superblock.data_block_size,
        parsed.superblock.hash_block_size, parsed.superblock.data_blocks);
    CHECK_EQ(error.code, ErrorCode::InvalidFecParameter);
}

int main() { return dmverity::testing::run_all(); }
