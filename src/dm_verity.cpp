// SPDX-License-Identifier: MIT

#include "dmverity/dm_verity.hpp"

#include <cstring>

#include "dmverity/sha.hpp"

namespace dmverity {
namespace {

DmvError make_error(ErrorCode code, const std::string& message) {
    return DmvError{code, message, TamperLocation{}};
}

std::uint32_t load_le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t load_le64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int index = 7; index >= 0; --index) {
        value = (value << 8) | static_cast<std::uint64_t>(p[index]);
    }
    return value;
}

bool is_power_of_two(std::uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

std::uint64_t ceil_div(std::uint64_t numerator, std::uint64_t denominator) {
    return (numerator + denominator - 1) / denominator;
}

const char kMagic[kSbMagicSize] = {'v', 'e', 'r', 'i', 't', 'y', 0, 0};

}  // namespace

bool is_valid_block_size(std::uint32_t value) {
    return value >= kMinBlockSize && value <= kMaxBlockSize &&
           is_power_of_two(value);
}

bool mul_overflows_u64(std::uint64_t a, std::uint64_t b) {
    if (a == 0 || b == 0) {
        return false;
    }
    return a > (UINT64_MAX / b);
}

std::size_t digest_size_for(HashAlgorithm algorithm) {
    return algorithm == HashAlgorithm::Sha256 ? Sha256::kDigestSize
                                              : Sha512::kDigestSize;
}

const char* algorithm_name(HashAlgorithm algorithm) {
    return algorithm == HashAlgorithm::Sha256 ? "sha256" : "sha512";
}

const char* error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok:
            return "Ok";
        case ErrorCode::InvalidArgument:
            return "InvalidArgument";
        case ErrorCode::BufferTooSmall:
            return "BufferTooSmall";
        case ErrorCode::BadMagic:
            return "BadMagic";
        case ErrorCode::UnsupportedVersion:
            return "UnsupportedVersion";
        case ErrorCode::UnsupportedHashType:
            return "UnsupportedHashType";
        case ErrorCode::UnsupportedAlgorithm:
            return "UnsupportedAlgorithm";
        case ErrorCode::InvalidBlockSize:
            return "InvalidBlockSize";
        case ErrorCode::InvalidDataBlocks:
            return "InvalidDataBlocks";
        case ErrorCode::DataSizeMismatch:
            return "DataSizeMismatch";
        case ErrorCode::MultiplicationOverflow:
            return "MultiplicationOverflow";
        case ErrorCode::InvalidSalt:
            return "InvalidSalt";
        case ErrorCode::SuperblockResidue:
            return "SuperblockResidue";
        case ErrorCode::HashesPerBlockTooSmall:
            return "HashesPerBlockTooSmall";
        case ErrorCode::HashImageTooSmall:
            return "HashImageTooSmall";
        case ErrorCode::HashImageSizeMismatch:
            return "HashImageSizeMismatch";
        case ErrorCode::HashBlockMismatch:
            return "HashBlockMismatch";
        case ErrorCode::PaddingPoison:
            return "PaddingPoison";
        case ErrorCode::RootDigestMismatch:
            return "RootDigestMismatch";
        case ErrorCode::InvalidRootDigest:
            return "InvalidRootDigest";
        case ErrorCode::InvalidFecParameter:
            return "InvalidFecParameter";
        case ErrorCode::FecRegionOverflow:
            return "FecRegionOverflow";
        case ErrorCode::FecRegionOverlap:
            return "FecRegionOverlap";
        case ErrorCode::BlockIndexOutOfRange:
            return "BlockIndexOutOfRange";
    }
    return "Unknown";
}

DmvError compute_tree_geometry(std::uint64_t data_blocks,
                               HashAlgorithm algorithm,
                               std::uint32_t hash_block_size,
                               TreeGeometry& geometry) {
    if (data_blocks == 0) {
        return make_error(ErrorCode::InvalidDataBlocks,
                          "data_blocks must be non-zero");
    }
    if (!is_valid_block_size(hash_block_size)) {
        return make_error(ErrorCode::InvalidBlockSize,
                          "hash_block_size must be a power of two in "
                          "[512, 65536]");
    }

    const std::size_t digest_size = digest_size_for(algorithm);
    const std::uint64_t hashes_per_block =
        static_cast<std::uint64_t>(hash_block_size) /
        static_cast<std::uint64_t>(digest_size);
    if (hashes_per_block < 2) {
        return make_error(ErrorCode::HashesPerBlockTooSmall,
                          "hashes_per_block must be >= 2");
    }

    geometry = TreeGeometry{};
    geometry.data_blocks = data_blocks;
    geometry.digest_size = digest_size;
    geometry.hash_block_size = hash_block_size;
    geometry.hashes_per_block = hashes_per_block;

    // Kernel verity_hash_at_level(): the number of hashes produced at level
    // 0 is data_blocks; the on-disk blocks of a level are
    // ceil(hashes / hashes_per_block). The next level hashes exactly those
    // blocks. The tree ends when a level stores the single root block.
    std::uint64_t hashes = data_blocks;
    while (true) {
        const std::uint64_t level_blocks = ceil_div(hashes, hashes_per_block);
        geometry.hashes_at_level.push_back(hashes);
        geometry.blocks_per_level.push_back(level_blocks);
        if (level_blocks == 1) {
            break;
        }
        hashes = level_blocks;
        if (geometry.blocks_per_level.size() > 128) {
            return make_error(ErrorCode::MultiplicationOverflow,
                              "Merkle tree height exceeds safety bound");
        }
    }

    geometry.levels =
        static_cast<int>(geometry.blocks_per_level.size());

    for (std::uint64_t blocks : geometry.blocks_per_level) {
        if (mul_overflows_u64(blocks, hash_block_size)) {
            return make_error(ErrorCode::MultiplicationOverflow,
                              "hash level byte size overflows uint64");
        }
        const std::uint64_t level_bytes =
            blocks * static_cast<std::uint64_t>(hash_block_size);
        if (level_bytes > UINT64_MAX - geometry.total_hash_bytes) {
            return make_error(ErrorCode::MultiplicationOverflow,
                              "total hash byte size overflows uint64");
        }
        geometry.total_hash_bytes += level_bytes;
        geometry.total_hash_blocks += blocks;
    }

    return DmvError{};
}

ParseResult parse_superblock(const std::uint8_t* raw, std::size_t raw_size,
                             const ParseOptions& options) {
    ParseResult result;
    auto fail = [&result](ErrorCode code, const std::string& message) {
        result.error = make_error(code, message);
        return result;
    };

    if (raw == nullptr) {
        return fail(ErrorCode::InvalidArgument, "null superblock buffer");
    }
    if (raw_size < kSuperblockSectorSize) {
        return fail(ErrorCode::BufferTooSmall,
                    "superblock buffer smaller than 512-byte sector");
    }

    // 1. Magic signature "verity\0\0".
    if (std::memcmp(raw + kSbOffsetMagic, kMagic, kSbMagicSize) != 0) {
        return fail(ErrorCode::BadMagic,
                    "missing 'verity\\0\\0' magic signature");
    }

    Superblock& sb = result.superblock;
    sb.raw_size = kSuperblockSectorSize;

    // 2. Version: only version 1 (salted) is accepted.
    sb.version = load_le32(raw + kSbOffsetVersion);
    if (sb.version != kSupportedVersion) {
        return fail(ErrorCode::UnsupportedVersion,
                    sb.version == 0
                        ? "version 0 rejected: deprecated unsalted format is "
                          "vulnerable to downgrade/confusion attacks"
                        : "unsupported superblock version (only version 1)");
    }

    // 3. Hash type: 1 = normal Merkle tree.
    sb.hash_type = load_le32(raw + kSbOffsetHashType);
    if (sb.hash_type != kMerkleHashType) {
        return fail(ErrorCode::UnsupportedHashType,
                    "hash_type must be 1 (Merkle tree)");
    }

    // 4. UUID (16 opaque bytes).
    std::memcpy(sb.uuid.data(), raw + kSbOffsetUuid, kSbUuidSize);

    // 5. Algorithm: sha256 / sha512 only; reject md5/sha1 downgrades.
    const std::uint8_t* algo_ptr = raw + kSbOffsetAlgorithm;
    std::size_t algo_len = 0;
    while (algo_len < kSbAlgorithmFieldSize && algo_ptr[algo_len] != 0) {
        ++algo_len;
    }
    if (algo_len == kSbAlgorithmFieldSize) {
        return fail(ErrorCode::UnsupportedAlgorithm,
                    "algorithm field is not NUL-terminated");
    }
    sb.algorithm_name.assign(reinterpret_cast<const char*>(algo_ptr),
                             algo_len);
    for (std::size_t index = algo_len + 1; index < kSbAlgorithmFieldSize;
         ++index) {
        if (algo_ptr[index] != 0) {
            return fail(ErrorCode::SuperblockResidue,
                        "non-zero residue in algorithm field padding");
        }
    }
    if (sb.algorithm_name == "sha256") {
        sb.algorithm = HashAlgorithm::Sha256;
    } else if (sb.algorithm_name == "sha512") {
        sb.algorithm = HashAlgorithm::Sha512;
    } else {
        return fail(ErrorCode::UnsupportedAlgorithm,
                    "algorithm '" + sb.algorithm_name +
                        "' rejected: only sha256/sha512 allowed (md5/sha1 "
                        "downgrade forbidden)");
    }
    sb.digest_size = digest_size_for(sb.algorithm);

    // 6. Mandatory zero padding at offsets 338..339. A maximally sized salt
    // legitimately spans these bytes, so only audit them when salt does not
    // cover them (salt layout is validated again below).
    const std::uint32_t early_salt_size =
        load_le32(raw + kSbOffsetSaltSize);
    const std::size_t early_salt_end =
        kSbOffsetSalt + static_cast<std::size_t>(early_salt_size);
    if (kSbPaddingOffset >= early_salt_end) {
        for (std::size_t index = kSbPaddingOffset;
             index < kSbPaddingOffset + kSbPaddingSize; ++index) {
            if (raw[index] != 0) {
                return fail(ErrorCode::SuperblockResidue,
                            "non-zero mandatory padding at offset 338");
            }
        }
    }

    // 7. Block sizes: power of two within [512, 65536].
    sb.data_block_size = load_le32(raw + kSbOffsetDataBlockSize);
    sb.hash_block_size = load_le32(raw + kSbOffsetHashBlockSize);
    if (!is_valid_block_size(sb.data_block_size)) {
        return fail(ErrorCode::InvalidBlockSize,
                    "data_block_size must be a power of two in [512, 65536]");
    }
    if (!is_valid_block_size(sb.hash_block_size)) {
        return fail(ErrorCode::InvalidBlockSize,
                    "hash_block_size must be a power of two in [512, 65536]");
    }

    // 8. Data blocks: non-zero, multiplication must not overflow uint64.
    sb.data_blocks = load_le64(raw + kSbOffsetDataBlocks);
    if (sb.data_blocks == 0) {
        return fail(ErrorCode::InvalidDataBlocks, "data_blocks is zero");
    }
    if (mul_overflows_u64(sb.data_blocks, sb.data_block_size)) {
        return fail(ErrorCode::MultiplicationOverflow,
                    "data_blocks * data_block_size overflows uint64");
    }

    // 9. Salt: 1..256 bytes in production; zero salt rejected by policy.
    const std::uint32_t salt_size = load_le32(raw + kSbOffsetSaltSize);
    if (salt_size > kSbMaxSaltSize) {
        return fail(ErrorCode::InvalidSalt,
                    "salt_size exceeds 256-byte maximum");
    }
    if (options.require_salt && salt_size == 0) {
        return fail(ErrorCode::InvalidSalt,
                    "zero-length salt rejected by production policy");
    }
    const std::size_t salt_end =
        kSbOffsetSalt + static_cast<std::size_t>(salt_size);
    if (salt_end > raw_size) {
        return fail(ErrorCode::BufferTooSmall,
                    "declared salt does not fit inside superblock buffer");
    }
    sb.salt.assign(raw + kSbOffsetSalt, raw + salt_end);
    sb.raw_size = salt_end;

    // 10. Any bytes past the declared layout must be zero (no hidden residue),
    //     and an exactly-sized buffer must not carry unaccounted bytes.
    for (std::size_t index = salt_end; index < raw_size; ++index) {
        if (raw[index] != 0) {
            return fail(ErrorCode::SuperblockResidue,
                        "non-zero residue after salt in superblock");
        }
    }
    if (options.require_exact_buffer &&
        raw_size != kSuperblockSectorSize &&
        raw_size != kSuperblockCanonicalSize) {
        return fail(ErrorCode::SuperblockResidue,
                    "superblock buffer must be 512 or 600 bytes");
    }
    if (salt_end > kSuperblockCanonicalSize) {
        return fail(ErrorCode::InvalidSalt,
                    "salt exceeds canonical 600-byte superblock layout");
    }

    DmvError geometry_error =
        compute_tree_geometry(sb.data_blocks, sb.algorithm,
                              sb.hash_block_size, result.geometry);
    if (geometry_error) {
        result.error = geometry_error;
        return result;
    }

    return result;
}
namespace {

// Byte offset of a given tree level inside the hash image.
std::uint64_t level_offset(const TreeGeometry& geometry, int level) {
    std::uint64_t offset = 0;
    for (int index = 0; index < level; ++index) {
        offset += geometry.blocks_per_level[static_cast<std::size_t>(index)] *
                  static_cast<std::uint64_t>(geometry.hash_block_size);
    }
    return offset;
}

DmvError check_inputs(const Superblock& superblock,
                      const TreeGeometry& geometry,
                      const std::uint8_t* data_image,
                      std::size_t data_image_size,
                      const std::uint8_t* hash_image,
                      std::size_t hash_image_size,
                      const std::vector<std::uint8_t>& expected_root) {
    if (data_image == nullptr || hash_image == nullptr) {
        return make_error(ErrorCode::InvalidArgument, "null image buffer");
    }
    if (expected_root.size() != superblock.digest_size) {
        return make_error(ErrorCode::InvalidRootDigest,
                          "pinned root digest length does not match digest "
                          "algorithm");
    }
    if (mul_overflows_u64(superblock.data_blocks,
                          superblock.data_block_size)) {
        return make_error(ErrorCode::MultiplicationOverflow,
                          "data_blocks * data_block_size overflows uint64");
    }
    const std::uint64_t expected_data_bytes =
        superblock.data_blocks *
        static_cast<std::uint64_t>(superblock.data_block_size);
    if (static_cast<std::uint64_t>(data_image_size) != expected_data_bytes) {
        return make_error(ErrorCode::DataSizeMismatch,
                          "data image size does not strictly match "
                          "data_blocks * data_block_size");
    }
    if (geometry.total_hash_bytes == 0 ||
        static_cast<std::uint64_t>(hash_image_size) <
            geometry.total_hash_bytes) {
        return make_error(ErrorCode::HashImageTooSmall,
                          "hash image smaller than required Merkle tree");
    }
    return DmvError{};
}

std::vector<std::uint8_t> salted_digest(
    const Superblock& superblock, const std::uint8_t* block,
    std::size_t block_size) {
    return compute_digest(superblock.algorithm, superblock.salt.data(),
                          superblock.salt.size(), block, block_size);
}

// Recompute one tree block and compare it against the stored block. Also
// audits the unused digest slots / tail bytes for non-zero padding poison.
DmvError verify_tree_block(const Superblock& superblock,
                           const TreeGeometry& geometry,
                           const std::uint8_t* source_base,
                           std::uint64_t source_stride,
                           std::uint64_t child_count,
                           int level, std::uint64_t tree_block,
                           const std::uint8_t* stored_block) {
    const std::size_t digest_size = geometry.digest_size;
    const std::uint64_t hashes_per_block = geometry.hashes_per_block;
    const std::uint32_t hash_block_size = geometry.hash_block_size;

    const std::uint64_t first_slot = tree_block * hashes_per_block;
    const std::uint64_t used_slots =
        child_count - first_slot < hashes_per_block
            ? child_count - first_slot
            : hashes_per_block;

    std::vector<std::uint8_t> rebuilt(hash_block_size, 0);
    for (std::uint64_t slot = 0; slot < used_slots; ++slot) {
        const std::uint64_t child_index = first_slot + slot;
        const std::uint8_t* child_block =
            source_base + child_index * source_stride;
        const std::vector<std::uint8_t> digest =
            salted_digest(superblock, child_block,
                          static_cast<std::size_t>(source_stride));
        std::memcpy(rebuilt.data() + slot * digest_size, digest.data(),
                    digest_size);

        // Precise first-mismatch localization.
        if (std::memcmp(stored_block + slot * digest_size, digest.data(),
                        digest_size) != 0) {
            std::uint64_t mismatch_byte = 0;
            while (mismatch_byte < digest_size &&
                   stored_block[slot * digest_size + mismatch_byte] ==
                       digest[static_cast<std::size_t>(mismatch_byte)]) {
                ++mismatch_byte;
            }
            TamperLocation location;
            location.level = level;
            location.tree_block = tree_block;
            location.slot_index = slot;
            location.byte_offset = slot * digest_size + mismatch_byte;
            location.child_block = child_index;
            return DmvError{ErrorCode::HashBlockMismatch,
                            "recomputed digest does not match hash tree "
                            "block",
                            location};
        }
    }

    // Padding audit: every byte beyond the used digest slots must be zero.
    const std::uint64_t used_bytes = used_slots * digest_size;
    for (std::uint64_t offset = used_bytes;
         offset < static_cast<std::uint64_t>(hash_block_size); ++offset) {
        if (stored_block[offset] != 0) {
            TamperLocation location;
            location.level = level;
            location.tree_block = tree_block;
            location.slot_index = used_slots;
            location.byte_offset = offset;
            location.child_block = first_slot + used_slots;
            return DmvError{ErrorCode::PaddingPoison,
                            "non-zero byte in hash block padding area",
                            location};
        }
    }
    return DmvError{};
}

}  // namespace
DmvError verify_block_path(const Superblock& superblock,
                           const TreeGeometry& geometry,
                           const std::uint8_t* data_image,
                           std::size_t data_image_size,
                           const std::uint8_t* hash_image,
                           std::size_t hash_image_size,
                           std::uint64_t block_index,
                           const std::vector<std::uint8_t>& expected_root) {
    DmvError input_error =
        check_inputs(superblock, geometry, data_image, data_image_size,
                     hash_image, hash_image_size, expected_root);
    if (input_error) {
        return input_error;
    }
    if (block_index >= geometry.data_blocks) {
        return make_error(ErrorCode::BlockIndexOutOfRange,
                          "block_index >= data_blocks");
    }

    const std::size_t digest_size = geometry.digest_size;
    const std::uint64_t hashes_per_block = geometry.hashes_per_block;
    const std::uint32_t hash_block_size = geometry.hash_block_size;

    // Walk bottom-up along the unique path of containing tree blocks.
    // entity_index identifies the child entity being hashed at each level:
    // a data block index at level 0, then a tree-block index on the level
    // below. tree_block is the on-disk block at this level that stores its
    // digest, and slot is its position inside that block.
    std::uint64_t entity_index = block_index;
    for (int level = 0; level < geometry.levels; ++level) {
        const std::uint64_t slot = entity_index % hashes_per_block;
        const std::uint64_t tree_block = entity_index / hashes_per_block;
        const std::uint64_t level_blocks =
            geometry.blocks_per_level[static_cast<std::size_t>(level)];
        if (tree_block >= level_blocks) {
            return make_error(ErrorCode::HashImageTooSmall,
                              "path tree block outside declared level");
        }

        const std::uint8_t* source_block =
            level == 0
                ? data_image +
                      entity_index *
                          static_cast<std::uint64_t>(
                              superblock.data_block_size)
                : hash_image + level_offset(geometry, level - 1) +
                      entity_index *
                          static_cast<std::uint64_t>(hash_block_size);
        const std::uint64_t source_stride =
            level == 0 ? superblock.data_block_size : hash_block_size;
        const std::vector<std::uint8_t> digest = salted_digest(
            superblock, source_block,
            static_cast<std::size_t>(source_stride));

        const std::uint8_t* stored_block =
            hash_image + level_offset(geometry, level) +
            tree_block * static_cast<std::uint64_t>(hash_block_size);
        const std::uint8_t* stored_digest =
            stored_block + slot * digest_size;
        if (std::memcmp(stored_digest, digest.data(), digest_size) != 0) {
            std::uint64_t mismatch_byte = 0;
            while (mismatch_byte < digest_size &&
                   stored_digest[mismatch_byte] ==
                       digest[static_cast<std::size_t>(mismatch_byte)]) {
                ++mismatch_byte;
            }
            TamperLocation location;
            location.level = level;
            location.tree_block = tree_block;
            location.slot_index = slot;
            location.byte_offset = slot * digest_size + mismatch_byte;
            location.child_block = entity_index;
            return DmvError{ErrorCode::HashBlockMismatch,
                            "Merkle path digest mismatch", location};
        }

        // Audit the padding of the touched last tree block as well, so a
        // hidden payload in an unused slot cannot bypass single-block checks.
        const std::uint64_t child_count =
            geometry.hashes_at_level[static_cast<std::size_t>(level)];
        if (tree_block == level_blocks - 1) {
            const std::uint64_t first_slot = tree_block * hashes_per_block;
            const std::uint64_t used_slots = child_count - first_slot;
            for (std::uint64_t offset = used_slots * digest_size;
                 offset < static_cast<std::uint64_t>(hash_block_size);
                 ++offset) {
                if (stored_block[offset] != 0) {
                    TamperLocation location;
                    location.level = level;
                    location.tree_block = tree_block;
                    location.slot_index = used_slots;
                    location.byte_offset = offset;
                    location.child_block = first_slot + used_slots;
                    return DmvError{
                        ErrorCode::PaddingPoison,
                        "non-zero byte in hash block padding area", location};
                }
            }
        }

        entity_index = tree_block;
    }

    // The traversed root digest must equal the pinned root hash.
    const std::uint8_t* root_block =
        hash_image + level_offset(geometry, geometry.root_level());
    if (std::memcmp(root_block, expected_root.data(),
                    superblock.digest_size) != 0) {
        TamperLocation location;
        location.level = geometry.root_level();
        location.tree_block = 0;
        location.slot_index = 0;
        location.byte_offset = 0;
        location.child_block = 0;
        return DmvError{ErrorCode::RootDigestMismatch,
                        "path root digest differs from pinned root hash",
                        location};
    }
    return DmvError{};
}
DmvError verify_image(const Superblock& superblock,
                      const TreeGeometry& geometry,
                      const std::uint8_t* data_image,
                      std::size_t data_image_size,
                      const std::uint8_t* hash_image,
                      std::size_t hash_image_size,
                      const std::vector<std::uint8_t>& expected_root,
                      const VerifyOptions& options) {
    DmvError input_error =
        check_inputs(superblock, geometry, data_image, data_image_size,
                     hash_image, hash_image_size, expected_root);
    if (input_error) {
        return input_error;
    }
    if (options.require_exact_hash_size &&
        static_cast<std::uint64_t>(hash_image_size) !=
            geometry.total_hash_bytes) {
        return make_error(ErrorCode::HashImageSizeMismatch,
                          "hash image size does not strictly equal the "
                          "recomputed Merkle tree size");
    }

    const std::uint32_t hash_block_size = geometry.hash_block_size;

    for (int level = 0; level < geometry.levels; ++level) {
        const std::uint64_t level_blocks =
            geometry.blocks_per_level[static_cast<std::size_t>(level)];
        const std::uint64_t child_count =
            geometry.hashes_at_level[static_cast<std::size_t>(level)];
        const std::uint8_t* source_base =
            level == 0 ? data_image
                       : hash_image + level_offset(geometry, level - 1);
        const std::uint64_t source_stride =
            level == 0 ? superblock.data_block_size : hash_block_size;
        const std::uint8_t* level_base =
            hash_image + level_offset(geometry, level);

        for (std::uint64_t tree_block = 0; tree_block < level_blocks;
             ++tree_block) {
            const std::uint8_t* stored_block =
                level_base + tree_block *
                                 static_cast<std::uint64_t>(hash_block_size);
            DmvError block_error = verify_tree_block(
                superblock, geometry, source_base, source_stride, child_count,
                level, tree_block, stored_block);
            if (block_error) {
                return block_error;
            }
        }
    }

    // Root digest: the single digest in the root tree block must match the
    // externally pinned signature root hash byte for byte.
    const int root_level = geometry.root_level();
    const std::uint8_t* root_block =
        hash_image + level_offset(geometry, root_level);
    if (std::memcmp(root_block, expected_root.data(),
                    superblock.digest_size) != 0) {
        TamperLocation location;
        location.level = root_level;
        location.tree_block = 0;
        location.slot_index = 0;
        std::uint64_t mismatch_byte = 0;
        while (mismatch_byte < superblock.digest_size &&
               root_block[mismatch_byte] ==
                   expected_root[static_cast<std::size_t>(mismatch_byte)]) {
            ++mismatch_byte;
        }
        location.byte_offset = mismatch_byte;
        location.child_block = 0;
        return DmvError{ErrorCode::RootDigestMismatch,
                        "computed root digest differs from pinned root hash",
                        location};
    }

    return DmvError{};
}

DmvError audit_fec_parameters(const FecParameters& fec,
                              const TreeGeometry& geometry,
                              std::uint32_t data_block_size,
                              std::uint32_t hash_block_size,
                              std::uint64_t data_blocks) {
    // fec_blocks == 0 explicitly disables FEC.
    if (fec.fec_blocks == 0) {
        if (fec.fec_roots != 0 || fec.fec_start != 0) {
            return make_error(ErrorCode::InvalidFecParameter,
                              "FEC disabled but fec_roots/fec_start are "
                              "non-zero");
        }
        return DmvError{};
    }

    // Kernel constraint: RS roots are 2..24 inclusive.
    if (fec.fec_roots < 2 || fec.fec_roots > 24) {
        return make_error(ErrorCode::InvalidFecParameter,
                          "fec_roots must be in [2, 24]");
    }
    if (!is_valid_block_size(data_block_size) ||
        !is_valid_block_size(hash_block_size)) {
        return make_error(ErrorCode::InvalidBlockSize,
                          "block sizes must be powers of two in [512, 65536]");
    }
    if (data_blocks == 0 || geometry.total_hash_blocks == 0) {
        return make_error(ErrorCode::InvalidDataBlocks,
                          "data/hash layout must be non-empty");
    }

    // FEC covers data area + hash area expressed in data-block units. The
    // kernel requires the hash area length to be an integer number of data
    // blocks; audit the same alignment before multiplying.
    if (mul_overflows_u64(geometry.total_hash_blocks, hash_block_size)) {
        return make_error(ErrorCode::MultiplicationOverflow,
                          "hash area byte size overflows uint64");
    }
    const std::uint64_t hash_bytes =
        geometry.total_hash_blocks *
        static_cast<std::uint64_t>(hash_block_size);
    if (hash_bytes % static_cast<std::uint64_t>(data_block_size) != 0) {
        return make_error(ErrorCode::InvalidFecParameter,
                          "hash area is not aligned to data blocks for FEC");
    }
    const std::uint64_t hash_blocks_in_data_units =
        hash_bytes / static_cast<std::uint64_t>(data_block_size);

    if (mul_overflows_u64(data_blocks, data_block_size)) {
        return make_error(ErrorCode::MultiplicationOverflow,
                          "data area byte size overflows uint64");
    }
    if (data_blocks > UINT64_MAX - hash_blocks_in_data_units) {
        return make_error(ErrorCode::FecRegionOverflow,
                          "data + hash block span overflows uint64");
    }
    const std::uint64_t covered_blocks =
        data_blocks + hash_blocks_in_data_units;

    // fec_start must point past the whole protected region.
    if (fec.fec_start < covered_blocks) {
        return make_error(ErrorCode::FecRegionOverlap,
                          "fec_start overlaps the data/hash region");
    }
    // fec_start + fec_blocks must not wrap around uint64.
    if (mul_overflows_u64(fec.fec_blocks,
                          static_cast<std::uint64_t>(data_block_size)) ||
        fec.fec_blocks > UINT64_MAX - fec.fec_start) {
        return make_error(ErrorCode::FecRegionOverflow,
                          "fec_start + fec_blocks overflows uint64");
    }

    // Kernel geometry: RS(255) code requires fec_blocks * fec_roots to cover
    // the protected region.
    if (mul_overflows_u64(fec.fec_blocks,
                          static_cast<std::uint64_t>(fec.fec_roots))) {
        return make_error(ErrorCode::FecRegionOverflow,
                          "fec_blocks * fec_roots overflows uint64");
    }
    if (fec.fec_blocks * static_cast<std::uint64_t>(fec.fec_roots) <
        covered_blocks) {
        return make_error(ErrorCode::InvalidFecParameter,
                          "fec_blocks * fec_roots cannot cover the protected "
                          "region");
    }
    return DmvError{};
}

}  // namespace dmverity
