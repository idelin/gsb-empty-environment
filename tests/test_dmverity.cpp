// Self-contained unit tests for the dm-verity verification library.
// No third-party test framework: a minimal ASSERT_* harness reports failures
// and returns a non-zero process exit code on any failure.

#include "dmverity/builder.hpp"
#include "dmverity/verity.hpp"

#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Status = dmverity::Status;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                              \
    do {                                                              \
        ++g_checks;                                                   \
        if (!(condition)) {                                           \
            ++g_failures;                                             \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__       \
                      << " CHECK(" #condition ")\n";                  \
        }                                                             \
    } while (0)

#define CHECK_STATUS(actual, expected)                                \
    do {                                                              \
        ++g_checks;                                                   \
        dmverity::Status actual_status = (actual);                    \
        if (actual_status != (expected)) {                            \
            ++g_failures;                                             \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__       \
                      << " expected "                                 \
                      << dmverity::statusString(expected) << " got "  \
                      << dmverity::statusString(actual_status) << '\n';\
        }                                                             \
    } while (0)

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::vector<uint8_t> from_hex(const std::string& hex) {
    std::vector<uint8_t> bytes;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        int hi = hex_value(hex[i]);
        int lo = hex_value(hex[i + 1]);
        bytes.push_back(uint8_t((hi << 4) | lo));
    }
    return bytes;
}

[[maybe_unused]] std::vector<uint8_t> repeat(uint8_t value, size_t length) {
    return std::vector<uint8_t>(length, value);
}

bool equal_bytes(const std::vector<uint8_t>& a,
                 const std::vector<uint8_t>& b) {
    return a.size() == b.size() &&
           std::memcmp(a.data(), b.data(), a.size()) == 0;
}

void test_sha256_kat() {
    const uint8_t abc[] = {'a', 'b', 'c'};
    auto digest = dmverity::sha256(abc, sizeof(abc));
    auto expected = from_hex(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(equal_bytes(std::vector<uint8_t>(digest.begin(), digest.end()),
                      expected));

    auto empty = dmverity::sha256(nullptr, 0);
    auto empty_expected = from_hex(
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(equal_bytes(
        std::vector<uint8_t>(empty.begin(), empty.end()), empty_expected));

    // One million 'a' characters: exercises multi-block streaming, the
    // message schedule and length encoding.
    std::vector<uint8_t> million(1000000u, uint8_t('a'));
    auto million_digest = dmverity::sha256(million.data(), million.size());
    auto million_expected = from_hex(
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    CHECK(equal_bytes(
        std::vector<uint8_t>(million_digest.begin(), million_digest.end()),
        million_expected));
}

void test_sha512_kat() {
    const uint8_t abc[] = {'a', 'b', 'c'};
    auto digest = dmverity::sha512(abc, sizeof(abc));
    auto expected = from_hex(
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
        "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    CHECK(equal_bytes(std::vector<uint8_t>(digest.begin(), digest.end()),
                      expected));

    auto empty = dmverity::sha512(nullptr, 0);
    auto empty_expected = from_hex(
        "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
        "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    CHECK(equal_bytes(
        std::vector<uint8_t>(empty.begin(), empty.end()), empty_expected));

    // 112-byte input spans a full SHA-512 block plus padding block.
    std::vector<uint8_t> block112(112u, uint8_t('x'));
    auto multi = dmverity::sha512(block112.data(), block112.size());
    auto multi_expected = from_hex(
        "a3722b515ef40c910f2419f6e0da8ca51d410114ce6272faae64045f9e9f630e"
        "7fa8dd5a3243c9860b899d148c3da4bc0f9e07454542604d030bb55531fe0d5b");
    CHECK(equal_bytes(
        std::vector<uint8_t>(multi.begin(), multi.end()), multi_expected));
}

struct TestImage {
    dmverity::BuiltImage built;
    std::vector<uint8_t> raw_data;
};

dmverity::BuildParams make_params(dmverity::HashAlgorithm algorithm,
                                  uint32_t block_size, uint64_t blocks,
                                  const std::vector<uint8_t>& salt) {
    dmverity::BuildParams params;
    params.algorithm = algorithm;
    params.data_block_size = block_size;
    params.hash_block_size = block_size;
    params.data_blocks = blocks;
    params.salt = salt.empty() ? nullptr : salt.data();
    params.salt_size = salt.size();
    return params;
}

dmverity::VerifyOptions root_options(const dmverity::BuiltImage& image) {
    dmverity::VerifyOptions options;
    options.expected_root = image.root_digest.data();
    options.expected_root_size = image.root_digest.size();
    return options;
}

TestImage build_image(dmverity::HashAlgorithm algorithm,
                      uint32_t block_size, uint64_t blocks,
                      const std::vector<uint8_t>& salt,
                      uint32_t hash_block_size = 0) {
    TestImage test;
    test.raw_data = repeat(uint8_t(0x5a),
                           static_cast<size_t>(blocks) * block_size);
    for (uint64_t i = 0; i < blocks; ++i) {
        test.raw_data[static_cast<size_t>(i) * block_size] =
            uint8_t(i & 0xffu);
    }
    dmverity::BuildParams params =
        make_params(algorithm, block_size, blocks, salt);
    if (hash_block_size != 0u) {
        params.hash_block_size = hash_block_size;
    }
    params.data = test.raw_data.data();
    CHECK_STATUS(dmverity::buildVerityImage(params, test.built),
                 dmverity::Status::Ok);
    return test;
}

dmverity::Status run_full_verify(const dmverity::BuiltImage& image) {
    dmverity::SuperblockInfo info;
    dmverity::Status parse_status =
        dmverity::parseSuperblock(image.bytes.data(), info);
    if (parse_status != dmverity::Status::Ok) {
        return parse_status;
    }
    dmverity::TreeLayout layout;
    dmverity::Status layout_status = dmverity::computeTreeLayout(info, layout);
    if (layout_status != dmverity::Status::Ok) {
        return layout_status;
    }
    dmverity::MemoryBlockReader reader(image.bytes.data(),
                                       image.bytes.size());
    return dmverity::verifyImage(reader, info, layout, image.layout,
                                 root_options(image));
}

void test_build_and_full_verify() {
    // Multi-level trees for both algorithms; 4096/32 -> 128 slots per block.
    TestImage sha256_image =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 300, {0x01, 0x02});
    TestImage sha512_image =
        build_image(dmverity::HashAlgorithm::Sha512, 4096, 300, {0x03});

    CHECK_STATUS(run_full_verify(sha256_image.built), dmverity::Status::Ok);
    CHECK_STATUS(run_full_verify(sha512_image.built), dmverity::Status::Ok);

    // Single-block image: only a root level exists.
    TestImage single =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 1, {});
    CHECK_STATUS(run_full_verify(single.built), dmverity::Status::Ok);

    // Exact fan-out boundary and a larger block size.
    const uint64_t small_fan_out = 512u / 32u;  // 16 slots per 512 hash block.
    TestImage boundary = build_image(dmverity::HashAlgorithm::Sha256, 512,
                                     small_fan_out * small_fan_out *
                                         small_fan_out,
                                     {0x09});
    CHECK_STATUS(run_full_verify(boundary.built), dmverity::Status::Ok);
    CHECK(boundary.built.tree.levels.size() == 3u);

    TestImage large_block =
        build_image(dmverity::HashAlgorithm::Sha256, 65536, 5, {});
    CHECK_STATUS(run_full_verify(large_block.built), dmverity::Status::Ok);
}

void test_single_block_inclusion() {
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 300, {0x07});
    const dmverity::BuiltImage& image = test.built;

    dmverity::SuperblockInfo info;
    CHECK_STATUS(dmverity::parseSuperblock(image.bytes.data(), info),
                 dmverity::Status::Ok);
    dmverity::TreeLayout layout;
    CHECK_STATUS(dmverity::computeTreeLayout(info, layout),
                 dmverity::Status::Ok);
    dmverity::MemoryBlockReader reader(image.bytes.data(),
                                       image.bytes.size());

    for (uint64_t idx : {uint64_t(0), uint64_t(1), uint64_t(127),
                         uint64_t(128), uint64_t(299)}) {
        CHECK_STATUS(dmverity::verifyDataBlock(reader, info, layout,
                                               image.layout, idx,
                                               root_options(image)),
                     dmverity::Status::Ok);

        dmverity::MerkleProof proof;
        CHECK_STATUS(dmverity::buildInclusionPath(layout, idx, proof),
                     dmverity::Status::Ok);
        CHECK(proof.steps.size() == layout.levels.size());
        CHECK(proof.data_block_index == idx);
        CHECK_STATUS(dmverity::verifyInclusionPath(reader, info, layout,
                                                   image.layout, proof,
                                                   root_options(image)),
                     dmverity::Status::Ok);
    }

    // Out-of-range indices are rejected before any I/O.
    CHECK_STATUS(dmverity::verifyDataBlock(reader, info, layout,
                                           image.layout, info.data_blocks,
                                           root_options(image)),
                 dmverity::Status::BlockIndexOutOfRange);
    dmverity::MerkleProof bad_proof;
    CHECK_STATUS(dmverity::buildInclusionPath(layout, info.data_blocks,
                                              bad_proof),
                 dmverity::Status::BlockIndexOutOfRange);
}

// Copy a built image and return a parsed reader/context bundle for tampering.
struct PreparedImage {
    std::vector<uint8_t> bytes;
    dmverity::SuperblockInfo info;
    dmverity::TreeLayout layout;
    dmverity::ImageLayout extents;
    dmverity::VerifyOptions options;
};

PreparedImage prepare(const dmverity::BuiltImage& source) {
    PreparedImage prepared;
    prepared.bytes = source.bytes;
    CHECK_STATUS(dmverity::parseSuperblock(prepared.bytes.data(),
                                           prepared.info),
                 dmverity::Status::Ok);
    CHECK_STATUS(dmverity::computeTreeLayout(prepared.info,
                                             prepared.layout),
                 dmverity::Status::Ok);
    prepared.extents = source.layout;
    prepared.options = root_options(source);
    return prepared;
}

struct ReusableReader {
    static dmverity::Status full(const PreparedImage& prepared) {
        dmverity::MemoryBlockReader reader(prepared.bytes.data(),
                                           prepared.bytes.size());
        return dmverity::verifyImage(reader, prepared.info, prepared.layout,
                                     prepared.extents, prepared.options);
    }

    static dmverity::Status single(const PreparedImage& prepared,
                                   uint64_t block_idx) {
        dmverity::MemoryBlockReader reader(prepared.bytes.data(),
                                           prepared.bytes.size());
        return dmverity::verifyDataBlock(reader, prepared.info,
                                         prepared.layout, prepared.extents,
                                         block_idx, prepared.options);
    }
};

void test_data_tamper() {
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 300, {0x11});
    PreparedImage prepared = prepare(test.built);

    // Flip a byte in the middle data block.
    size_t target = size_t(prepared.extents.data.byte_offset) + 137u * 4096u +
                    123u;
    prepared.bytes[target] ^= 0x01u;

    CHECK_STATUS(ReusableReader::full(prepared),
                 dmverity::Status::DataBlockMismatch);
    CHECK_STATUS(ReusableReader::single(prepared, 137),
                 dmverity::Status::DataBlockMismatch);
    // Unaffected blocks still verify through their own inclusion paths.
    CHECK_STATUS(ReusableReader::single(prepared, 136),
                 dmverity::Status::Ok);
}

void test_hash_tamper() {
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 300, {0x22});
    const dmverity::TreeLayout& layout = test.built.tree;
    PreparedImage prepared = prepare(test.built);

    // Flip a byte inside a valid digest slot on an internal (non-root) level.
    size_t level_index = layout.levels.size() - 1u;  // leaf level
    const dmverity::TreeLevel& level = layout.levels[level_index];
    uint64_t hash_block = level.start_block + 1u;
    size_t offset = size_t(prepared.extents.hash.byte_offset) +
                    size_t(hash_block) * 4096u + 5u;
    prepared.bytes[offset] ^= 0x80u;

    CHECK_STATUS(ReusableReader::full(prepared),
                 dmverity::Status::DataBlockMismatch);

    // Tamper with the root block itself (valid slot region).
    PreparedImage root_tamper = prepare(test.built);
    size_t root_offset =
        size_t(root_tamper.extents.hash.byte_offset) + 3u;
    root_tamper.bytes[root_offset] ^= 0x01u;
    dmverity::Status root_status = ReusableReader::full(root_tamper);
    CHECK(root_status == dmverity::Status::HashBlockMismatch ||
          root_status == dmverity::Status::RootDigestMismatch);
}

void test_nonzero_padding() {
    // 300 data blocks -> leaf level has a partially filled last hash block,
    // leaving unused digest slots that must stay zero.
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 300, {0x33});
    PreparedImage prepared = prepare(test.built);
    const dmverity::TreeLayout& layout = prepared.layout;

    size_t leaf = layout.levels.size() - 1u;
    const dmverity::TreeLevel& leaf_level = layout.levels[leaf];
    uint64_t last_block_in_level = leaf_level.block_count - 1u;
    uint64_t last_block =
        leaf_level.start_block + last_block_in_level;
    size_t valid_slots =
        size_t(leaf_level.digest_count -
               last_block_in_level * uint64_t(layout.hashes_per_block));
    size_t padding_offset = size_t(prepared.extents.hash.byte_offset) +
                            size_t(last_block) * 4096u +
                            valid_slots * layout.digest_size;
    CHECK(padding_offset <
          size_t(prepared.extents.hash.byte_offset) +
              (size_t(last_block) + 1u) * 4096u);
    prepared.bytes[padding_offset] = 0x7eu;  // hidden byte in padding area.

    CHECK_STATUS(ReusableReader::full(prepared),
                 dmverity::Status::NonZeroPadding);
    // A single-block path that walks the poisoned leaf also detects it.
    CHECK_STATUS(ReusableReader::single(prepared, 299),
                 dmverity::Status::NonZeroPadding);

    // Root-level padding: a tree whose root block has unused trailing slots.
    TestImage small =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 2, {});
    PreparedImage root_padding = prepare(small.built);
    CHECK(small.built.tree.levels.size() == 1u);
    size_t root_valid_slots =
        size_t(small.built.tree.levels[0].digest_count);
    size_t root_pad = size_t(root_padding.extents.hash.byte_offset) +
                      root_valid_slots * small.built.tree.digest_size;
    root_padding.bytes[root_pad] = 0x11u;
    CHECK_STATUS(ReusableReader::full(root_padding),
                 dmverity::Status::NonZeroPadding);
}

void test_salt_binding() {
    std::vector<uint8_t> salt = {0x44, 0x55, 0x66};
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 50, salt);
    PreparedImage prepared = prepare(test.built);

    // Correct salt (explicitly supplied) verifies.
    dmverity::VerifyOptions with_salt = prepared.options;
    with_salt.expected_salt = salt.data();
    with_salt.expected_salt_size = salt.size();
    dmverity::MemoryBlockReader reader(prepared.bytes.data(),
                                       prepared.bytes.size());
    CHECK_STATUS(dmverity::verifyImage(reader, prepared.info,
                                       prepared.layout, prepared.extents,
                                       with_salt),
                 dmverity::Status::Ok);

    // Wrong salt value is rejected outright.
    std::vector<uint8_t> wrong = {0x44, 0x55, 0x67};
    with_salt.expected_salt = wrong.data();
    CHECK_STATUS(dmverity::verifyImage(reader, prepared.info,
                                       prepared.layout, prepared.extents,
                                       with_salt),
                 dmverity::Status::SaltMismatch);

    // Wrong salt length is rejected.
    std::vector<uint8_t> short_salt = {0x44, 0x55};
    with_salt.expected_salt = short_salt.data();
    with_salt.expected_salt_size = short_salt.size();
    CHECK_STATUS(dmverity::verifyImage(reader, prepared.info,
                                       prepared.layout, prepared.extents,
                                       with_salt),
                 dmverity::Status::SaltMismatch);

    // A different salt fed through the builder yields a different root.
    TestImage other =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 50, {0x00});
    CHECK(!equal_bytes(test.built.root_digest, other.built.root_digest));
}

void test_out_of_range_and_overflow() {
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 10, {});
    PreparedImage prepared = prepare(test.built);

    CHECK_STATUS(ReusableReader::single(prepared, 10),
                 dmverity::Status::BlockIndexOutOfRange);
    CHECK_STATUS(ReusableReader::single(prepared, UINT64_MAX),
                 dmverity::Status::BlockIndexOutOfRange);

    // Malformed superblock claiming an enormous data set: layout arithmetic
    // must report overflow rather than wrap.
    dmverity::BuiltImage malformed = test.built;
    dmverity::detail::store_le64(malformed.bytes.data() +
                                     dmverity::OFF_DATA_BLOCKS,
                                 UINT64_MAX);
    dmverity::SuperblockInfo bad_info;
    CHECK_STATUS(dmverity::parseSuperblock(malformed.bytes.data(), bad_info),
                 dmverity::Status::Ok);
    dmverity::TreeLayout bad_layout;
    CHECK_STATUS(dmverity::computeTreeLayout(bad_info, bad_layout),
                 dmverity::Status::Overflow);

    // Offset overflow via a huge data extent.
    dmverity::ImageLayout overflow_layout = prepared.extents;
    overflow_layout.data.byte_offset = UINT64_MAX - 1u;
    dmverity::MemoryBlockReader reader(prepared.bytes.data(),
                                       prepared.bytes.size());
    CHECK_STATUS(dmverity::verifyDataBlock(reader, prepared.info,
                                           prepared.layout, overflow_layout,
                                           0, prepared.options),
                 dmverity::Status::Overflow);

    // Extent end overflow is rejected by the extent validator.
    dmverity::ImageExtent huge{UINT64_MAX, 8u};
    dmverity::ImageExtent normal{0u, 8u};
    CHECK_STATUS(dmverity::validateExtents(huge, normal),
                 dmverity::Status::Overflow);
}

void test_region_overlap() {
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 10, {});
    PreparedImage prepared = prepare(test.built);

    // Force the data area to start inside the hash tree area.
    dmverity::ImageLayout overlapping = prepared.extents;
    overlapping.data.byte_offset =
        prepared.extents.hash.byte_offset + 64u;
    dmverity::MemoryBlockReader reader(prepared.bytes.data(),
                                       prepared.bytes.size());
    CHECK_STATUS(dmverity::verifyImage(reader, prepared.info,
                                       prepared.layout, overlapping,
                                       prepared.options),
                 dmverity::Status::RegionOverlap);
    CHECK_STATUS(dmverity::verifyDataBlock(reader, prepared.info,
                                           prepared.layout, overlapping, 0,
                                           prepared.options),
                 dmverity::Status::RegionOverlap);

    // The clean layout itself must not be flagged.
    CHECK_STATUS(dmverity::validateExtents(prepared.extents.data,
                                           prepared.extents.hash),
                 dmverity::Status::Ok);
}

void test_malformed_superblock() {
    TestImage test =
        build_image(dmverity::HashAlgorithm::Sha256, 4096, 8, {0x55});

    auto corrupt = [&](size_t offset, const std::vector<uint8_t>& bytes) {
        std::vector<uint8_t> sb(test.built.bytes.begin(),
                                test.built.bytes.begin() +
                                    dmverity::SUPERBLOCK_SIZE);
        std::memcpy(sb.data() + offset, bytes.data(), bytes.size());
        dmverity::SuperblockInfo info;
        return dmverity::parseSuperblock(sb.data(), info);
    };

    std::vector<uint8_t> bad_magic = {'X', 'e', 'r', 'i', 't', 'y', 0, 0};
    CHECK_STATUS(corrupt(0, bad_magic), dmverity::Status::InvalidMagic);

    std::vector<uint8_t> bad_version = {0x02, 0x00, 0x00, 0x00};
    CHECK_STATUS(corrupt(dmverity::OFF_VERSION, bad_version),
                 dmverity::Status::UnsupportedVersion);

    std::vector<uint8_t> bad_hash_type = {0x00, 0x00, 0x00, 0x00};
    CHECK_STATUS(corrupt(dmverity::OFF_HASH_TYPE, bad_hash_type),
                 dmverity::Status::UnsupportedHashType);

    std::vector<uint8_t> bad_algorithm(32u, 0u);
    std::memcpy(bad_algorithm.data(), "md5", 4u);
    CHECK_STATUS(corrupt(dmverity::OFF_ALGORITHM, bad_algorithm),
                 dmverity::Status::InvalidAlgorithm);

    // 1024 is a power of two but below the 512..65536 lower bound only when
    // out of range; use 1000 (non power of two) and 131072 (out of range).
    std::vector<uint8_t> non_pow2 = {0xe8, 0x03, 0x00, 0x00};  // 1000
    CHECK_STATUS(corrupt(dmverity::OFF_DATA_BLOCK_SIZE, non_pow2),
                 dmverity::Status::InvalidBlockSize);
    std::vector<uint8_t> too_big = {0x00, 0x00, 0x02, 0x00};  // 131072
    CHECK_STATUS(corrupt(dmverity::OFF_HASH_BLOCK_SIZE, too_big),
                 dmverity::Status::InvalidBlockSize);

    // salt_size 257 exceeds the 256-byte bound.
    std::vector<uint8_t> bad_salt = {0x01, 0x01};
    CHECK_STATUS(corrupt(dmverity::OFF_SALT_SIZE, bad_salt),
                 dmverity::Status::SaltSizeOutOfRange);

    // Any non-zero byte in the trailing reserved region is rejected.
    std::vector<uint8_t> reserved_byte = {0x01};
    CHECK_STATUS(corrupt(dmverity::RESERVED_REGION_START + 10u,
                         reserved_byte),
                 dmverity::Status::ReservedRegionNonZero);
    CHECK_STATUS(corrupt(dmverity::OFF_PAD2 + 2u, reserved_byte),
                 dmverity::Status::ReservedRegionNonZero);

    // The unmodified superblock parses cleanly.
    dmverity::SuperblockInfo good;
    CHECK_STATUS(dmverity::parseSuperblock(test.built.bytes.data(), good),
                 dmverity::Status::Ok);
    CHECK(good.salt_size == 1u);
}

void test_unequal_block_sizes_and_sha512() {
    // Data blocks smaller than hash blocks: leaf digests still zero-pad the
    // data block up to hash_block_size before hashing.
    TestImage mixed =
        build_image(dmverity::HashAlgorithm::Sha256, 512, 5000, {0x66}, 4096);
    CHECK(mixed.built.tree.data_block_size == 512u);
    CHECK(mixed.built.tree.hash_block_size == 4096u);
    CHECK(mixed.built.tree.hashes_per_block == 4096u / 32u);
    CHECK_STATUS(run_full_verify(mixed.built), dmverity::Status::Ok);

    dmverity::SuperblockInfo info;
    CHECK_STATUS(dmverity::parseSuperblock(mixed.built.bytes.data(), info),
                 dmverity::Status::Ok);
    dmverity::TreeLayout layout;
    CHECK_STATUS(dmverity::computeTreeLayout(info, layout),
                 dmverity::Status::Ok);
    dmverity::MemoryBlockReader reader(mixed.built.bytes.data(),
                                       mixed.built.bytes.size());
    CHECK_STATUS(dmverity::verifyDataBlock(reader, info, layout,
                                           mixed.built.layout, 4999,
                                           root_options(mixed.built)),
                 dmverity::Status::Ok);

    // SHA-512 fan-out (4096/64 = 64) and a deeper tree.
    TestImage deep = build_image(dmverity::HashAlgorithm::Sha512, 4096,
                                 64u * 64u * 3u, {0x77});
    CHECK(deep.built.tree.digest_size == 64u);
    CHECK(deep.built.tree.hashes_per_block == 64u);
    CHECK(deep.built.tree.levels.size() == 3u);
    CHECK_STATUS(run_full_verify(deep.built), dmverity::Status::Ok);

    // Tamper detection still works with SHA-512.
    PreparedImage tampered = prepare(deep.built);
    size_t data_byte = size_t(tampered.extents.data.byte_offset) + 10u;
    tampered.bytes[data_byte] ^= 0x01u;
    CHECK_STATUS(ReusableReader::full(tampered),
                 dmverity::Status::DataBlockMismatch);
}

}  // namespace

int main() {
    test_sha256_kat();
    test_sha512_kat();
    test_build_and_full_verify();
    test_single_block_inclusion();
    test_data_tamper();
    test_hash_tamper();
    test_nonzero_padding();
    test_salt_binding();
    test_out_of_range_and_overflow();
    test_region_overlap();
    test_malformed_superblock();
    test_unequal_block_sizes_and_sha512();

    if (g_failures == 0) {
        std::cout << "PASS (" << g_checks << " checks)\n";
        return 0;
    }
    std::cout << "FAIL " << g_failures << " of " << g_checks << " checks\n";
    return 1;
}
