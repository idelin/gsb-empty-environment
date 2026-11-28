// SPDX-License-Identifier: MIT
//
// Test-only helpers that synthesize valid dm-verity images and serialize
// superblocks. Not part of the installed library interface.

#ifndef DMVERITY_TEST_HELPERS_HPP
#define DMVERITY_TEST_HELPERS_HPP

#include <cassert>
#include <cstring>
#include <string>
#include <vector>

#include "dmverity/dm_verity.hpp"
#include "dmverity/sha.hpp"

namespace dmverity {
namespace testutil {

inline void put_le32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value);
    p[1] = static_cast<std::uint8_t>(value >> 8);
    p[2] = static_cast<std::uint8_t>(value >> 16);
    p[3] = static_cast<std::uint8_t>(value >> 24);
}

inline void put_le64(std::uint8_t* p, std::uint64_t value) {
    for (int index = 0; index < 8; ++index) {
        p[index] = static_cast<std::uint8_t>(value >> (8 * index));
    }
}

struct ImageSpec {
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    std::uint32_t data_block_size = 512;
    std::uint32_t hash_block_size = 512;
    std::uint64_t data_blocks = 1;
    std::vector<std::uint8_t> salt = {0xA1, 0xB2, 0xC3};
    std::uint32_t version = kSupportedVersion;
    std::uint32_t hash_type = kMerkleHashType;
    std::string algorithm_override;  // Empty means use algorithm enum.
};

inline std::size_t digest_of(HashAlgorithm algorithm) {
    return algorithm == HashAlgorithm::Sha256 ? Sha256::kDigestSize
                                              : Sha512::kDigestSize;
}

inline std::vector<std::uint8_t> make_superblock(const ImageSpec& spec) {
    assert(spec.salt.size() <= kSbMaxSaltSize);
    const std::size_t salt_end =
        kSbOffsetSalt + static_cast<std::size_t>(spec.salt.size());
    const std::size_t raw_size = salt_end <= kSuperblockSectorSize
                                     ? kSuperblockSectorSize
                                     : kSuperblockCanonicalSize;
    std::vector<std::uint8_t> raw(raw_size, 0);
    static const char kMagicString[kSbMagicSize] = {'v', 'e', 'r', 'i',
                                                    't', 'y', 0,   0};
    std::memcpy(raw.data() + kSbOffsetMagic, kMagicString, kSbMagicSize);
    put_le32(raw.data() + kSbOffsetVersion, spec.version);
    put_le32(raw.data() + kSbOffsetHashType, spec.hash_type);

    const std::string algo_name = spec.algorithm_override.empty()
                                      ? std::string(algorithm_name(
                                            spec.algorithm))
                                      : spec.algorithm_override;
    assert(algo_name.size() < kSbAlgorithmFieldSize);
    std::memcpy(raw.data() + kSbOffsetAlgorithm, algo_name.data(),
                algo_name.size());

    put_le32(raw.data() + kSbOffsetDataBlockSize, spec.data_block_size);
    put_le32(raw.data() + kSbOffsetHashBlockSize, spec.hash_block_size);
    put_le64(raw.data() + kSbOffsetDataBlocks, spec.data_blocks);
    put_le32(raw.data() + kSbOffsetSaltSize,
             static_cast<std::uint32_t>(spec.salt.size()));
    std::memcpy(raw.data() + kSbOffsetSalt, spec.salt.data(),
                spec.salt.size());
    return raw;
}

struct BuiltImage {
    std::vector<std::uint8_t> superblock;
    std::vector<std::uint8_t> data;
    std::vector<std::uint8_t> hash;  // Merkle tree only, no superblock prefix
    std::vector<std::uint8_t> root;
    TreeGeometry geometry;
};

inline std::vector<std::uint8_t> salted_hash(
    const ImageSpec& spec, const std::uint8_t* block,
    std::size_t block_size) {
    return compute_digest(spec.algorithm, spec.salt.data(), spec.salt.size(),
                          block, block_size);
}

// Builds data image (deterministic content) plus the complete salted Merkle
// tree, zero-padding every partial hash block per the version-1 layout.
inline BuiltImage build_image(const ImageSpec& spec) {
    BuiltImage image;
    image.superblock = make_superblock(spec);

    const std::size_t digest_size = digest_of(spec.algorithm);
    const std::uint64_t hashes_per_block =
        static_cast<std::uint64_t>(spec.hash_block_size) /
        static_cast<std::uint64_t>(digest_size);
    assert(hashes_per_block >= 2);

    image.data.resize(static_cast<std::size_t>(
        spec.data_blocks * static_cast<std::uint64_t>(spec.data_block_size)));
    for (std::uint64_t block = 0; block < spec.data_blocks; ++block) {
        for (std::uint32_t byte = 0; byte < spec.data_block_size; ++byte) {
            const std::size_t index =
                static_cast<std::size_t>(
                    block * static_cast<std::uint64_t>(spec.data_block_size)) +
                byte;
            image.data[index] = static_cast<std::uint8_t>(
                (block * 1315423911ULL + byte * 2654435761ULL) & 0xFFU);
        }
    }

    // Mirror TreeGeometry exactly. On each level `entities` is the number of
    // child entities being hashed; the level stores ceil(entities/hpb)
    // blocks. The next level hashes those stored blocks, ending when the
    // stored level consists of a single root block.
    std::uint64_t entities = spec.data_blocks;
    std::uint64_t child_stride = spec.data_block_size;
    const std::uint8_t* child_base = image.data.data();

    while (true) {
        const std::uint64_t level_blocks =
            (entities + hashes_per_block - 1) / hashes_per_block;
        std::vector<std::uint8_t> level(
            static_cast<std::size_t>(
                level_blocks *
                static_cast<std::uint64_t>(spec.hash_block_size)),
            0);
        for (std::uint64_t block = 0; block < level_blocks; ++block) {
            std::uint8_t* out =
                level.data() +
                block * static_cast<std::uint64_t>(spec.hash_block_size);
            const std::uint64_t first = block * hashes_per_block;
            const std::uint64_t slots =
                entities - first < hashes_per_block
                    ? entities - first
                    : hashes_per_block;
            for (std::uint64_t slot = 0; slot < slots; ++slot) {
                const std::vector<std::uint8_t> digest = salted_hash(
                    spec, child_base + (first + slot) * child_stride,
                    static_cast<std::size_t>(child_stride));
                std::memcpy(out + slot * digest_size, digest.data(),
                            digest_size);
            }
        }
        image.hash.insert(image.hash.end(), level.begin(), level.end());

        if (level_blocks == 1) {
            image.root.assign(
                level.begin(),
                level.begin() + static_cast<std::ptrdiff_t>(digest_size));
            break;
        }
        child_base = image.hash.data() + image.hash.size() - level.size();
        child_stride = spec.hash_block_size;
        entities = level_blocks;
    }

    ParseResult parsed =
        parse_superblock(image.superblock.data(), image.superblock.size());
    assert(!parsed.error);
    image.geometry = parsed.geometry;
    return image;
}

}  // namespace testutil
}  // namespace dmverity

#endif  // DMVERITY_TEST_HELPERS_HPP
