// SPDX-License-Identifier: MIT
//
// Merkle geometry and full-tree verification tests.

#include <cstdint>
#include <cstring>

#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace dmverity;
using dmverity::testutil::ImageSpec;
using dmverity::testutil::build_image;

TEST_CASE("geometry/sha256-single-level") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.hash_block_size = 512;
    spec.data_blocks = 13;  // 13 hashes fit in one 16-slot block -> root.
    const auto image = build_image(spec);
    const TreeGeometry& geo = image.geometry;

    CHECK_EQ(geo.levels, 1);
    CHECK_EQ(geo.hashes_per_block, static_cast<std::uint64_t>(16));
    CHECK_EQ(geo.hashes_at_level[0], static_cast<std::uint64_t>(13));
    CHECK_EQ(geo.blocks_per_level[0], static_cast<std::uint64_t>(1));
    CHECK_EQ(geo.total_hash_blocks, static_cast<std::uint64_t>(1));
    CHECK_EQ(geo.total_hash_bytes, static_cast<std::uint64_t>(512));
}

TEST_CASE("geometry/sha256-two-levels-exact-fill") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.hash_block_size = 512;
    spec.data_blocks = 256;  // 256 -> 16 blocks -> 1 root block.
    const auto image = build_image(spec);
    const TreeGeometry& geo = image.geometry;

    CHECK_EQ(geo.levels, 2);
    CHECK_EQ(geo.hashes_at_level[0], static_cast<std::uint64_t>(256));
    CHECK_EQ(geo.blocks_per_level[0], static_cast<std::uint64_t>(16));
    CHECK_EQ(geo.hashes_at_level[1], static_cast<std::uint64_t>(16));
    CHECK_EQ(geo.blocks_per_level[1], static_cast<std::uint64_t>(1));
    CHECK_EQ(geo.total_hash_blocks, static_cast<std::uint64_t>(17));
}

TEST_CASE("geometry/sha256-three-levels") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.hash_block_size = 512;
    spec.data_blocks = 5000;  // 5000 hashes -> 313 -> 20 -> 2 -> 1
    const auto image = build_image(spec);
    const TreeGeometry& geo = image.geometry;

    // 5000 -> ceil/16 = 313 -> 20 -> 2 -> 1: four tree levels.
    CHECK_EQ(geo.levels, 4);
    CHECK_EQ(geo.hashes_at_level[0], static_cast<std::uint64_t>(5000));
    CHECK_EQ(geo.blocks_per_level[0], static_cast<std::uint64_t>(313));
    CHECK_EQ(geo.blocks_per_level[1], static_cast<std::uint64_t>(20));
    CHECK_EQ(geo.blocks_per_level[2], static_cast<std::uint64_t>(2));
    CHECK_EQ(geo.blocks_per_level[3], static_cast<std::uint64_t>(1));
    CHECK_EQ(geo.total_hash_blocks,
             static_cast<std::uint64_t>(313 + 20 + 2 + 1));
}

TEST_CASE("geometry/sha512-three-levels") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha512;
    spec.hash_block_size = 512;
    spec.data_blocks = 600;  // 600 hashes (8/block) -> 75 -> 10 -> 2 -> 1
    const auto image = build_image(spec);
    const TreeGeometry& geo = image.geometry;

    CHECK_EQ(geo.hashes_per_block, static_cast<std::uint64_t>(8));
    CHECK_EQ(geo.levels, 4);
    CHECK_EQ(geo.blocks_per_level[0], static_cast<std::uint64_t>(75));
    CHECK_EQ(geo.blocks_per_level[1], static_cast<std::uint64_t>(10));
    CHECK_EQ(geo.blocks_per_level[2], static_cast<std::uint64_t>(2));
    CHECK_EQ(geo.blocks_per_level[3], static_cast<std::uint64_t>(1));
}

TEST_CASE("geometry/zero-data-blocks-rejected") {
    TreeGeometry geometry;
    DmvError error =
        compute_tree_geometry(0, HashAlgorithm::Sha256, 512, geometry);
    CHECK_EQ(error.code, ErrorCode::InvalidDataBlocks);
}

TEST_CASE("geometry/mul-overflow-helper-and-block-size-guard") {
    CHECK(mul_overflows_u64(UINT64_MAX, 2));
    CHECK(mul_overflows_u64(UINT64_MAX / 2 + 1, 2));
    CHECK(!mul_overflows_u64(UINT64_MAX / 2, 2));
    CHECK(!mul_overflows_u64(0, UINT64_MAX));
    CHECK(!is_valid_block_size(511));
    CHECK(is_valid_block_size(512));
    CHECK(is_valid_block_size(65536));
    CHECK(!is_valid_block_size(131072));
}

TEST_CASE("verify/overflow-geometry-rejected-even-with-valid-looking-inputs") {
    ImageSpec spec;
    spec.data_blocks = 4;
    const auto image = build_image(spec);
    ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    // Forge an overflowing data_blocks value while keeping buffers unchanged;
    // the verifier must refuse before touching memory.
    parsed.superblock.data_blocks = UINT64_MAX / 64 + 1;
    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK_EQ(error.code, ErrorCode::MultiplicationOverflow);

    DmvError path_error = verify_block_path(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), 0,
        image.root);
    CHECK_EQ(path_error.code, ErrorCode::MultiplicationOverflow);
}

TEST_CASE("verify/sha256-single-level-full-image") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.data_blocks = 13;
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK(!error);
}

TEST_CASE("verify/sha512-multi-level-full-image") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha512;
    spec.hash_block_size = 512;
    spec.data_blocks = 2000;  // 2000 -> 250 -> 32 -> 4 -> 1
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK(!error);
    CHECK_EQ(parsed.geometry.levels, 4);
}

TEST_CASE("verify/sha256-three-level-full-image-and-all-paths") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.data_blocks = 5000;  // 5000 -> 313 -> 20 -> 2 -> 1
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK(!error);
    CHECK_EQ(parsed.geometry.levels, 4);

    for (std::uint64_t block = 0; block < spec.data_blocks; ++block) {
        DmvError path_error = verify_block_path(
            parsed.superblock, parsed.geometry, image.data.data(),
            image.data.size(), image.hash.data(), image.hash.size(), block,
            image.root);
        CHECK(!path_error);
    }
}

TEST_CASE("verify/data-size-mismatch-detected") {
    ImageSpec spec;
    spec.data_blocks = 10;
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    std::vector<std::uint8_t> truncated = image.data;
    truncated.pop_back();
    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, truncated.data(),
        truncated.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK_EQ(error.code, ErrorCode::DataSizeMismatch);
}

TEST_CASE("verify/hash-image-too-small-detected") {
    ImageSpec spec;
    spec.data_blocks = 40;
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    std::vector<std::uint8_t> truncated(
        image.hash.begin(),
        image.hash.end() -
            static_cast<std::ptrdiff_t>(spec.hash_block_size));
    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), truncated.data(), truncated.size(), image.root);
    CHECK_EQ(error.code, ErrorCode::HashImageTooSmall);
}

TEST_CASE("verify/hash-image-strict-size-enforced") {
    ImageSpec spec;
    spec.data_blocks = 5;
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    std::vector<std::uint8_t> padded = image.hash;
    padded.push_back(0);
    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), padded.data(), padded.size(), image.root);
    CHECK_EQ(error.code, ErrorCode::HashImageSizeMismatch);

    VerifyOptions options;
    options.require_exact_hash_size = false;
    DmvError relaxed = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), padded.data(), padded.size(), image.root, options);
    CHECK(!relaxed);
}

TEST_CASE("verify/mismatched-data-and-hash-block-sizes") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.data_block_size = 512;
    spec.hash_block_size = 4096;  // 128 sha256 digests per hash block
    spec.data_blocks = 300;
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    CHECK_EQ(parsed.geometry.hashes_per_block,
             static_cast<std::uint64_t>(128));
    CHECK_EQ(parsed.geometry.levels, 2);  // 300 -> 3 blocks -> root

    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK(!error);

    DmvError path_error = verify_block_path(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), 299,
        image.root);
    CHECK(!path_error);
}

TEST_CASE("verify/sha512-single-level-with-padding") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha512;  // 8 digests per 512-byte block
    spec.hash_block_size = 512;
    spec.data_blocks = 3;  // 3 used slots, 5 unused -> tail must be zero
    const auto image = build_image(spec);
    const ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());

    CHECK_EQ(parsed.geometry.levels, 1);
    DmvError error = verify_image(
        parsed.superblock, parsed.geometry, image.data.data(),
        image.data.size(), image.hash.data(), image.hash.size(), image.root);
    CHECK(!error);
}

int main() { return dmverity::testing::run_all(); }
