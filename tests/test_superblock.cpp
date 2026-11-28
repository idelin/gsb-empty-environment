// SPDX-License-Identifier: MIT
//
// Superblock parsing and security-baseline audit tests.

#include <cstring>

#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace dmverity;
using dmverity::testutil::ImageSpec;
using dmverity::testutil::build_image;
using dmverity::testutil::make_superblock;

namespace {

ParseResult parse(const std::vector<std::uint8_t>& raw,
                  const ParseOptions& options = {}) {
    return parse_superblock(raw.data(), raw.size(), options);
}

}  // namespace

TEST_CASE("superblock/valid-sha256-baseline") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha256;
    spec.data_block_size = 512;
    spec.hash_block_size = 512;
    spec.data_blocks = 7;
    const auto image = build_image(spec);

    const ParseResult result = parse(image.superblock);
    CHECK(!result.error);
    CHECK_EQ(result.superblock.version, kSupportedVersion);
    CHECK_EQ(result.superblock.algorithm, HashAlgorithm::Sha256);
    CHECK_EQ(result.superblock.algorithm_name, std::string("sha256"));
    CHECK_EQ(result.superblock.digest_size,
             static_cast<std::size_t>(32));
    CHECK_EQ(result.superblock.data_blocks,
             static_cast<std::uint64_t>(7));
    CHECK_EQ(result.superblock.salt, spec.salt);
}

TEST_CASE("superblock/valid-sha512-baseline") {
    ImageSpec spec;
    spec.algorithm = HashAlgorithm::Sha512;
    spec.data_block_size = 4096;
    spec.hash_block_size = 4096;
    spec.data_blocks = 3;
    const auto image = build_image(spec);

    const ParseResult result = parse(image.superblock);
    CHECK(!result.error);
    CHECK_EQ(result.superblock.algorithm, HashAlgorithm::Sha512);
    CHECK_EQ(result.superblock.digest_size,
             static_cast<std::size_t>(64));
}

TEST_CASE("superblock/buffer-too-small") {
    std::vector<std::uint8_t> raw(511, 0);
    const ParseResult result = parse(raw);
    CHECK(result.error);
    CHECK_EQ(result.error.code, ErrorCode::BufferTooSmall);
}

TEST_CASE("superblock/bad-magic") {
    auto raw = make_superblock(ImageSpec{});
    raw[kSbOffsetMagic + 2] = 'X';
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::BadMagic);
}

TEST_CASE("superblock/version-0-downgrade-rejected") {
    ImageSpec spec;
    spec.version = 0;
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::UnsupportedVersion);
}

TEST_CASE("superblock/unknown-version-rejected") {
    ImageSpec spec;
    spec.version = 99;
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::UnsupportedVersion);
}

TEST_CASE("superblock/hash-type-must-be-merkle") {
    ImageSpec spec;
    spec.hash_type = 0;
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::UnsupportedHashType);
}

TEST_CASE("superblock/sha1-downgrade-rejected") {
    ImageSpec spec;
    spec.algorithm_override = "sha1";
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::UnsupportedAlgorithm);
}

TEST_CASE("superblock/md5-downgrade-rejected") {
    ImageSpec spec;
    spec.algorithm_override = "md5";
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::UnsupportedAlgorithm);
}

TEST_CASE("superblock/algorithm-not-nul-terminated") {
    auto raw = make_superblock(ImageSpec{});
    for (std::size_t index = 0; index < kSbAlgorithmFieldSize; ++index) {
        raw[kSbOffsetAlgorithm + index] = 'x';
    }
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::UnsupportedAlgorithm);
}

TEST_CASE("superblock/block-size-boundaries") {
    const std::uint32_t bad[] = {256, 1023, 65537, 1000, 0};
    for (std::uint32_t value : bad) {
        ImageSpec spec;
        spec.data_block_size = 512;
        spec.hash_block_size = value == 0 ? 512 : value;
        if (value == 0) {
            spec.hash_block_size = 512;
            spec.data_block_size = 0;
        }
        const auto raw = make_superblock(spec);
        const ParseResult result = parse(raw);
        CHECK_EQ(result.error.code, ErrorCode::InvalidBlockSize);
    }

    const std::uint32_t good[] = {512, 1024, 4096, 32768, 65536};
    for (std::uint32_t value : good) {
        ImageSpec spec;
        spec.data_block_size = value;
        spec.hash_block_size = value;
        const auto image = build_image(spec);
        const ParseResult result = parse(image.superblock);
        CHECK(!result.error);
    }
}

TEST_CASE("superblock/data-blocks-zero-rejected") {
    ImageSpec spec;
    spec.data_blocks = 0;
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::InvalidDataBlocks);
}

TEST_CASE("superblock/multiplication-overflow-rejected") {
    ImageSpec spec;
    spec.data_block_size = 65536;
    spec.data_blocks = UINT64_MAX / 4096 + 1;
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::MultiplicationOverflow);
}

TEST_CASE("superblock/zero-salt-rejected-by-policy") {
    ImageSpec spec;
    spec.salt.clear();
    const auto raw = make_superblock(spec);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::InvalidSalt);

    // Explicitly relaxed policy still parses (defense-in-depth knob).
    ParseOptions options;
    options.require_salt = false;
    const ParseResult relaxed = parse_superblock(raw.data(), raw.size(),
                                                 options);
    CHECK(!relaxed.error);
}

TEST_CASE("superblock/salt-too-large-rejected") {
    ImageSpec spec;
    spec.salt.assign(256, 0x7E);
    auto raw = make_superblock(spec);
    // Forge a salt_size of 257 without the helper's safety assertion.
    testutil::put_le32(raw.data() + kSbOffsetSaltSize, 257);
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::InvalidSalt);
}

TEST_CASE("superblock/large-salt-uses-600-byte-layout") {
    ImageSpec spec;
    spec.salt.assign(200, 0x44);  // 84 + 200 = 284, fits 600 bytes
    auto raw = make_superblock(spec);
    raw.resize(kSuperblockCanonicalSize, 0);
    const ParseResult result = parse(raw);
    CHECK(!result.error);
    CHECK_EQ(result.superblock.salt.size(),
             static_cast<std::size_t>(200));
}

TEST_CASE("superblock/padding-residue-detected") {
    auto raw = make_superblock(ImageSpec{});
    raw[kSbPaddingOffset] = 0x01;
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::SuperblockResidue);
}

TEST_CASE("superblock/trailing-garbage-detected") {
    auto raw = make_superblock(ImageSpec{});
    raw.resize(520, 0);
    raw[519] = 0xAB;
    const ParseResult result = parse(raw);
    CHECK_EQ(result.error.code, ErrorCode::SuperblockResidue);
}

int main() { return dmverity::testing::run_all(); }
