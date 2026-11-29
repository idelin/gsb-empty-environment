// Inline implementation of the dm-verity verification library.
//
// Include dmverity/verity.hpp instead; that header pulls this file in.

#ifndef DMVERITY_VERITY_IMPL_HPP
#define DMVERITY_VERITY_IMPL_HPP

#include "dmverity/verity.hpp"

#include <cstring>

namespace dmverity {

namespace detail {

inline uint16_t load_le16(const uint8_t* p) noexcept {
    return uint16_t(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
}

inline uint32_t load_le32(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline uint64_t load_le64(const uint8_t* p) noexcept {
    return uint64_t(load_le32(p)) |
           (uint64_t(load_le32(p + 4)) << 32);
}

inline void store_le32(uint8_t* p, uint32_t v) noexcept {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

inline void store_le64(uint8_t* p, uint64_t v) noexcept {
    store_le32(p, uint32_t(v));
    store_le32(p + 4, uint32_t(v >> 32));
}

inline bool is_power_of_two(uint32_t value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

inline bool add_overflow(uint64_t a, uint64_t b, uint64_t& out) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_add_overflow(a, b, &out);
#else
    out = a + b;
    return out < a;
#endif
}

inline bool mul_overflow(uint64_t a, uint64_t b, uint64_t& out) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_mul_overflow(a, b, &out);
#else
    out = a * b;
    return b != 0 && a != 0 && (out / b != a);
#endif
}

inline bool is_all_zero(const uint8_t* data, size_t length) noexcept {
    for (size_t i = 0; i < length; ++i) {
        if (data[i] != 0u) {
            return false;
        }
    }
    return true;
}

inline bool constant_time_equal(const uint8_t* a, const uint8_t* b,
                                size_t length) noexcept {
    uint8_t diff = 0;
    for (size_t i = 0; i < length; ++i) {
        diff = uint8_t(diff | uint8_t(a[i] ^ b[i]));
    }
    return diff == 0u;
}

// Returns the number of valid digest slots in the given hash block for a level
// holding digest_count slots with hashes_per_block slots per block.
inline size_t valid_slots(uint64_t digest_count, size_t hashes_per_block,
                          uint64_t block_index) noexcept {
    uint64_t before = uint64_t(hashes_per_block) * block_index;
    uint64_t remaining = digest_count - before;
    return remaining < uint64_t(hashes_per_block)
               ? size_t(remaining)
               : hashes_per_block;
}

// Computes Hash(salt || block_bytes), zero-padding block_bytes up to
// hash_block_size per dm-verity hash type 1.
inline void salted_digest(HashAlgorithm algorithm, const uint8_t* salt,
                          size_t salt_size, const uint8_t* block_bytes,
                          size_t block_bytes_size, uint32_t hash_block_size,
                          uint8_t* out) noexcept {
    static const uint8_t zeros[MAX_BLOCK_SIZE] = {};
    if (algorithm == HashAlgorithm::Sha256) {
        Sha256 hasher;
        hasher.update(salt, salt_size);
        hasher.update(block_bytes, block_bytes_size);
        if (block_bytes_size < hash_block_size) {
            hasher.update(zeros,
                          size_t(hash_block_size) - block_bytes_size);
        }
        hasher.finish(out);
    } else {
        Sha512 hasher;
        hasher.update(salt, salt_size);
        hasher.update(block_bytes, block_bytes_size);
        if (block_bytes_size < hash_block_size) {
            hasher.update(zeros,
                          size_t(hash_block_size) - block_bytes_size);
        }
        hasher.finish(out);
    }
}

}  // namespace detail

inline const char* statusString(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::InvalidArgument:
            return "invalid argument";
        case Status::InvalidMagic:
            return "invalid superblock magic";
        case Status::UnsupportedVersion:
            return "unsupported superblock version";
        case Status::UnsupportedHashType:
            return "unsupported hash type";
        case Status::InvalidAlgorithm:
            return "unsupported digest algorithm";
        case Status::InvalidBlockSize:
            return "invalid block size";
        case Status::InvalidDataBlocks:
            return "invalid data block count";
        case Status::SaltSizeOutOfRange:
            return "salt size out of range";
        case Status::ReservedRegionNonZero:
            return "non-zero reserved region";
        case Status::Overflow:
            return "64-bit arithmetic overflow";
        case Status::RegionOverlap:
            return "data and hash regions overlap";
        case Status::ReadFailed:
            return "block read failed";
        case Status::NonZeroPadding:
            return "non-zero hash block padding";
        case Status::DataBlockMismatch:
            return "data block digest mismatch";
        case Status::HashBlockMismatch:
            return "internal hash block mismatch";
        case Status::RootDigestMismatch:
            return "root digest mismatch";
        case Status::BlockIndexOutOfRange:
            return "data block index out of range";
        case Status::SaltMismatch:
            return "salt mismatch";
    }
    return "unknown status";
}

inline size_t digestSize(HashAlgorithm algorithm) noexcept {
    return algorithm == HashAlgorithm::Sha256 ? Sha256::DIGEST_SIZE
                                              : Sha512::DIGEST_SIZE;
}

inline const char* algorithmName(HashAlgorithm algorithm) noexcept {
    return algorithm == HashAlgorithm::Sha256 ? "sha256" : "sha512";
}

inline Status parseSuperblock(const uint8_t superblock[SUPERBLOCK_SIZE],
                              SuperblockInfo& info) noexcept {
    static const uint8_t expected_magic[MAGIC_SIZE] = {'v', 'e', 'r', 'i',
                                                       't', 'y', 0, 0};
    if (std::memcmp(superblock, expected_magic, MAGIC_SIZE) != 0) {
        return Status::InvalidMagic;
    }

    if (detail::load_le32(superblock + OFF_VERSION) != SUPPORTED_VERSION) {
        return Status::UnsupportedVersion;
    }
    if (detail::load_le32(superblock + OFF_HASH_TYPE) !=
        SUPPORTED_HASH_TYPE) {
        return Status::UnsupportedHashType;
    }

    std::memcpy(info.uuid.data(), superblock + OFF_UUID, UUID_SIZE);

    char algorithm_name[ALGORITHM_FIELD_SIZE + 1] = {};
    std::memcpy(algorithm_name, superblock + OFF_ALGORITHM,
                ALGORITHM_FIELD_SIZE);
    if (std::strcmp(algorithm_name, "sha256") == 0) {
        info.algorithm = HashAlgorithm::Sha256;
    } else if (std::strcmp(algorithm_name, "sha512") == 0) {
        info.algorithm = HashAlgorithm::Sha512;
    } else {
        return Status::InvalidAlgorithm;
    }

    info.data_block_size =
        detail::load_le32(superblock + OFF_DATA_BLOCK_SIZE);
    info.hash_block_size =
        detail::load_le32(superblock + OFF_HASH_BLOCK_SIZE);
    auto valid_block_size = [](uint32_t size) {
        return size >= MIN_BLOCK_SIZE && size <= MAX_BLOCK_SIZE &&
               detail::is_power_of_two(size);
    };
    if (!valid_block_size(info.data_block_size) ||
        !valid_block_size(info.hash_block_size)) {
        return Status::InvalidBlockSize;
    }

    info.data_blocks = detail::load_le64(superblock + OFF_DATA_BLOCKS);
    if (info.data_blocks == 0u) {
        return Status::InvalidDataBlocks;
    }

    info.salt_size = detail::load_le16(superblock + OFF_SALT_SIZE);
    if (info.salt_size > SALT_MAX_SIZE) {
        return Status::SaltSizeOutOfRange;
    }
    std::memcpy(info.salt.data(), superblock + OFF_SALT, SALT_MAX_SIZE);

    info.data_block_relative =
        detail::load_le64(superblock + OFF_DATA_AREA_START);
    info.hash_block_relative =
        detail::load_le64(superblock + OFF_HASH_AREA_START);

    // Explicitly reserved/padding fields must all be zero, together with the
    // trailing unused tail of the 512-byte on-disk superblock.
    if (!detail::is_all_zero(superblock + OFF_PAD, PAD_SIZE) ||
        !detail::is_all_zero(superblock + OFF_PAD2, PAD2_SIZE) ||
        !detail::is_all_zero(superblock + RESERVED_REGION_START,
                             SUPERBLOCK_SIZE - RESERVED_REGION_START)) {
        return Status::ReservedRegionNonZero;
    }

    return Status::Ok;
}

inline Status computeTreeLayout(const SuperblockInfo& info,
                                TreeLayout& layout) noexcept {
    layout = TreeLayout{};
    layout.algorithm = info.algorithm;
    layout.data_block_size = info.data_block_size;
    layout.hash_block_size = info.hash_block_size;
    layout.data_blocks = info.data_blocks;
    layout.digest_size = digestSize(info.algorithm);

    uint64_t hpb = uint64_t(info.hash_block_size) /
                   uint64_t(layout.digest_size);
    if (hpb == 0u ||
        uint64_t(info.hash_block_size) % uint64_t(layout.digest_size) != 0u) {
        return Status::InvalidBlockSize;
    }
    layout.hashes_per_block = size_t(hpb);

    // Build levels from the leaf layer up to the single root block.  The root
    // ends up at level index 0.
    std::vector<TreeLevel> bottom_up;
    uint64_t current = info.data_blocks;
    uint64_t total = 0;
    for (unsigned depth = 0; depth < 64u; ++depth) {
        uint64_t blocks = current / hpb;
        if (current % hpb != 0u) {
            if (blocks == UINT64_MAX) {
                return Status::Overflow;
            }
            ++blocks;
        }
        bottom_up.push_back(TreeLevel{current, blocks, 0});
        uint64_t new_total;
        if (detail::add_overflow(total, blocks, new_total)) {
            return Status::Overflow;
        }
        total = new_total;
        if (blocks == 1u) {
            break;
        }
        current = blocks;
    }
    if (bottom_up.empty() || bottom_up.back().block_count != 1u) {
        return Status::Overflow;
    }

    layout.levels.reserve(bottom_up.size());
    for (auto it = bottom_up.rbegin(); it != bottom_up.rend(); ++it) {
        layout.levels.push_back(*it);
    }

    // Root block is the first block of the hash area; each lower level follows
    // the previous one contiguously.
    uint64_t cursor = 0;
    for (TreeLevel& level : layout.levels) {
        level.start_block = cursor;
        uint64_t next;
        if (detail::add_overflow(cursor, level.block_count, next)) {
            return Status::Overflow;
        }
        cursor = next;
    }
    layout.total_hash_blocks = total;

    uint64_t hash_bytes;
    if (detail::mul_overflow(total, uint64_t(info.hash_block_size),
                             hash_bytes)) {
        return Status::Overflow;
    }
    layout.total_hash_bytes = hash_bytes;

    uint64_t data_bytes;
    if (detail::mul_overflow(info.data_blocks,
                             uint64_t(info.data_block_size), data_bytes)) {
        return Status::Overflow;
    }

    return Status::Ok;
}

inline Status validateExtents(const ImageExtent& data,
                              const ImageExtent& hash) noexcept {
    uint64_t data_end;
    uint64_t hash_end;
    if (detail::add_overflow(data.byte_offset, data.byte_length, data_end) ||
        detail::add_overflow(hash.byte_offset, hash.byte_length, hash_end)) {
        return Status::Overflow;
    }
    if (data.byte_length == 0u || hash.byte_length == 0u) {
        return Status::InvalidArgument;
    }
    bool overlap = (data.byte_offset < hash_end &&
                    hash.byte_offset < data_end);
    return overlap ? Status::RegionOverlap : Status::Ok;
}

namespace detail {

struct VerifyContext {
    BlockReader* reader = nullptr;
    const SuperblockInfo* info = nullptr;
    const TreeLayout* layout = nullptr;
    const ImageLayout* extents = nullptr;
    const uint8_t* salt = nullptr;
    size_t salt_size = 0;
};

inline Status data_block_offset(const VerifyContext& ctx, uint64_t block_idx,
                                uint64_t& offset) noexcept {
    uint64_t relative;
    if (mul_overflow(block_idx, uint64_t(ctx.info->data_block_size),
                     relative)) {
        return Status::Overflow;
    }
    if (add_overflow(ctx.extents->data.byte_offset, relative, offset)) {
        return Status::Overflow;
    }
    return Status::Ok;
}

inline Status hash_block_offset(const VerifyContext& ctx,
                                uint64_t hash_block_index,
                                uint64_t& offset) noexcept {
    uint64_t relative;
    if (mul_overflow(hash_block_index,
                     uint64_t(ctx.info->hash_block_size), relative)) {
        return Status::Overflow;
    }
    if (add_overflow(ctx.extents->hash.byte_offset, relative, offset)) {
        return Status::Overflow;
    }
    return Status::Ok;
}

// Hashes one data block: Hash(salt || data block), streaming the block in
// hash-block-sized chunks and zero-padding up to hash_block_size.
inline Status hash_data_block(VerifyContext& ctx, uint64_t block_idx,
                              uint8_t* scratch, uint8_t* digest) noexcept {
    uint64_t offset;
    Status status = data_block_offset(ctx, block_idx, offset);
    if (status != Status::Ok) {
        return status;
    }

    const uint32_t hbs = ctx.info->hash_block_size;
    const uint32_t dbs = ctx.info->data_block_size;
    static const uint8_t zeros[MAX_BLOCK_SIZE] = {};

    if (ctx.info->algorithm == HashAlgorithm::Sha256) {
        Sha256 hasher;
        hasher.update(ctx.salt, ctx.salt_size);
        uint32_t remaining = dbs;
        while (remaining != 0u) {
            uint32_t chunk = remaining < hbs ? remaining : hbs;
            if (!ctx.reader->read(offset, scratch, size_t(chunk))) {
                return Status::ReadFailed;
            }
            hasher.update(scratch, size_t(chunk));
            offset += uint64_t(chunk);
            remaining -= chunk;
        }
        if (dbs < hbs) {
            hasher.update(zeros, size_t(hbs) - size_t(dbs));
        }
        hasher.finish(digest);
    } else {
        Sha512 hasher;
        hasher.update(ctx.salt, ctx.salt_size);
        uint32_t remaining = dbs;
        while (remaining != 0u) {
            uint32_t chunk = remaining < hbs ? remaining : hbs;
            if (!ctx.reader->read(offset, scratch, size_t(chunk))) {
                return Status::ReadFailed;
            }
            hasher.update(scratch, size_t(chunk));
            offset += uint64_t(chunk);
            remaining -= chunk;
        }
        if (dbs < hbs) {
            hasher.update(zeros, size_t(hbs) - size_t(dbs));
        }
        hasher.finish(digest);
    }
    return Status::Ok;
}

// Reads one hash block and audits unused trailing digest slots for hidden
// (steganographic) non-zero bytes.
inline Status read_hash_block(VerifyContext& ctx, size_t level_index,
                              uint64_t block_in_level,
                              uint8_t* block) noexcept {
    const TreeLevel& level = ctx.layout->levels[level_index];
    if (block_in_level >= level.block_count) {
        return Status::BlockIndexOutOfRange;
    }
    uint64_t absolute_index;
    if (add_overflow(level.start_block, block_in_level, absolute_index)) {
        return Status::Overflow;
    }
    uint64_t offset;
    Status status = hash_block_offset(ctx, absolute_index, offset);
    if (status != Status::Ok) {
        return status;
    }
    if (!ctx.reader->read(offset, block,
                          size_t(ctx.info->hash_block_size))) {
        return Status::ReadFailed;
    }

    size_t valid = valid_slots(level.digest_count,
                               ctx.layout->hashes_per_block, block_in_level);
    size_t padding_start = valid * ctx.layout->digest_size;
    if (!is_all_zero(block + padding_start,
                     size_t(ctx.info->hash_block_size) - padding_start)) {
        return Status::NonZeroPadding;
    }
    return Status::Ok;
}

inline Status resolve_salt(const SuperblockInfo& info,
                           const VerifyOptions& options,
                           VerifyContext& ctx) noexcept {
    if (options.expected_salt != nullptr) {
        if (options.expected_salt_size != size_t(info.salt_size) ||
            !constant_time_equal(options.expected_salt, info.salt.data(),
                                 size_t(info.salt_size))) {
            return Status::SaltMismatch;
        }
    }
    ctx.salt = info.salt.data();
    ctx.salt_size = size_t(info.salt_size);
    return Status::Ok;
}

}  // namespace detail

inline Status verifyImage(BlockReader& reader, const SuperblockInfo& info,
                          const TreeLayout& layout,
                          const ImageLayout& extents,
                          const VerifyOptions& options) noexcept {
    if (options.expected_root == nullptr ||
        options.expected_root_size != layout.digest_size) {
        return Status::InvalidArgument;
    }
    Status extent_status = validateExtents(extents.data, extents.hash);
    if (extent_status != Status::Ok) {
        return extent_status;
    }

    detail::VerifyContext ctx;
    ctx.reader = &reader;
    ctx.info = &info;
    ctx.layout = &layout;
    ctx.extents = &extents;
    Status salt_status = detail::resolve_salt(info, options, ctx);
    if (salt_status != Status::Ok) {
        return salt_status;
    }

    uint8_t block[MAX_BLOCK_SIZE];
    uint8_t scratch[MAX_BLOCK_SIZE];
    uint8_t digest[Sha512::DIGEST_SIZE];
    const size_t ds = layout.digest_size;
    const size_t hpb = layout.hashes_per_block;
    const size_t leaf = layout.levels.size() - 1u;

    // First pass: audit every hash block's unused trailing slots so hidden
    // steganographic bytes are always reported before any content binding.
    for (size_t level_index = 0; level_index < layout.levels.size();
         ++level_index) {
        const TreeLevel& audit_level = layout.levels[level_index];
        for (uint64_t hb = 0; hb < audit_level.block_count; ++hb) {
            Status audit_status =
                detail::read_hash_block(ctx, level_index, hb, block);
            if (audit_status != Status::Ok) {
                return audit_status;
            }
        }
    }

    // Leaf layer: bind every data block to its leaf hash slot.
    const TreeLevel& leaf_level = layout.levels[leaf];
    for (uint64_t hb = 0; hb < leaf_level.block_count; ++hb) {
        Status read_status = detail::read_hash_block(ctx, leaf, hb, block);
        if (read_status != Status::Ok) {
            return read_status;
        }
        size_t valid = detail::valid_slots(leaf_level.digest_count, hpb, hb);
        for (size_t slot = 0; slot < valid; ++slot) {
            uint64_t data_idx =
                uint64_t(hb) * uint64_t(hpb) + uint64_t(slot);
            Status data_status =
                detail::hash_data_block(ctx, data_idx, scratch, digest);
            if (data_status != Status::Ok) {
                return data_status;
            }
            if (!detail::constant_time_equal(digest, block + (slot * ds),
                                             ds)) {
                return Status::DataBlockMismatch;
            }
        }
    }

    // Internal layers: each child hash block must match its parent slot.
    for (size_t level_index = leaf; level_index > 0u; --level_index) {
        const TreeLevel& child_level = layout.levels[level_index];
        uint64_t cached_parent = UINT64_MAX;
        for (uint64_t cb = 0; cb < child_level.block_count; ++cb) {
            uint64_t parent_block = cb / uint64_t(hpb);
            if (parent_block != cached_parent) {
                Status parent_status = detail::read_hash_block(
                    ctx, level_index - 1u, parent_block, scratch);
                if (parent_status != Status::Ok) {
                    return parent_status;
                }
                cached_parent = parent_block;
            }
            Status child_status =
                detail::read_hash_block(ctx, level_index, cb, block);
            if (child_status != Status::Ok) {
                return child_status;
            }
            detail::salted_digest(info.algorithm, ctx.salt, ctx.salt_size,
                                  block, size_t(info.hash_block_size),
                                  info.hash_block_size, digest);
            size_t slot = size_t(cb % uint64_t(hpb));
            if (!detail::constant_time_equal(digest,
                                             scratch + (slot * ds), ds)) {
                return Status::HashBlockMismatch;
            }
        }
    }

    // Root block integrity against the externally provisioned root digest.
    Status root_read = detail::read_hash_block(ctx, 0, 0, block);
    if (root_read != Status::Ok) {
        return root_read;
    }
    detail::salted_digest(info.algorithm, ctx.salt, ctx.salt_size, block,
                          size_t(info.hash_block_size),
                          info.hash_block_size, digest);
    if (!detail::constant_time_equal(digest, options.expected_root, ds)) {
        return Status::RootDigestMismatch;
    }
    return Status::Ok;
}

inline Status verifyDataBlock(BlockReader& reader,
                              const SuperblockInfo& info,
                              const TreeLayout& layout,
                              const ImageLayout& extents,
                              uint64_t block_idx,
                              const VerifyOptions& options) noexcept {
    if (options.expected_root == nullptr ||
        options.expected_root_size != layout.digest_size) {
        return Status::InvalidArgument;
    }
    if (block_idx >= info.data_blocks) {
        return Status::BlockIndexOutOfRange;
    }
    Status extent_status = validateExtents(extents.data, extents.hash);
    if (extent_status != Status::Ok) {
        return extent_status;
    }

    detail::VerifyContext ctx;
    ctx.reader = &reader;
    ctx.info = &info;
    ctx.layout = &layout;
    ctx.extents = &extents;
    Status salt_status = detail::resolve_salt(info, options, ctx);
    if (salt_status != Status::Ok) {
        return salt_status;
    }

    uint8_t block[MAX_BLOCK_SIZE];
    uint8_t scratch[MAX_BLOCK_SIZE];
    uint8_t current[Sha512::DIGEST_SIZE];
    const size_t ds = layout.digest_size;
    const size_t hpb = layout.hashes_per_block;

    Status data_status =
        detail::hash_data_block(ctx, block_idx, scratch, current);
    if (data_status != Status::Ok) {
        return data_status;
    }

    // Audit the root block's padding first so hidden trailing bytes are never
    // masked by an unrelated slot-binding failure on a single-level tree.
    Status root_audit = detail::read_hash_block(ctx, 0, 0, scratch);
    if (root_audit != Status::Ok) {
        return root_audit;
    }

    uint64_t slot_index = block_idx;
    size_t leaf = layout.levels.size() - 1u;
    for (size_t level_index = leaf; level_index > 0u; --level_index) {
        uint64_t block_in_level = slot_index / uint64_t(hpb);
        size_t slot = size_t(slot_index % uint64_t(hpb));
        Status read_status =
            detail::read_hash_block(ctx, level_index, block_in_level, block);
        if (read_status != Status::Ok) {
            return read_status;
        }
        Status mismatch = (level_index == leaf)
                              ? Status::DataBlockMismatch
                              : Status::HashBlockMismatch;
        if (!detail::constant_time_equal(current, block + (slot * ds), ds)) {
            return mismatch;
        }
        detail::salted_digest(info.algorithm, ctx.salt, ctx.salt_size, block,
                              size_t(info.hash_block_size),
                              info.hash_block_size, current);
        slot_index = block_in_level;
    }

    // Root: verify the final slot binding, then the published root digest.
    size_t root_slot = size_t(slot_index % uint64_t(hpb));
    Status root_read = detail::read_hash_block(ctx, 0, 0, block);
    if (root_read != Status::Ok) {
        return root_read;
    }
    if (!detail::constant_time_equal(current, block + (root_slot * ds), ds)) {
        return Status::HashBlockMismatch;
    }
    detail::salted_digest(info.algorithm, ctx.salt, ctx.salt_size, block,
                          size_t(info.hash_block_size),
                          info.hash_block_size, current);
    if (!detail::constant_time_equal(current, options.expected_root, ds)) {
        return Status::RootDigestMismatch;
    }
    return Status::Ok;
}

inline Status buildInclusionPath(const TreeLayout& layout,
                                 uint64_t block_idx,
                                 MerkleProof& proof) noexcept {
    if (block_idx >= layout.data_blocks) {
        return Status::BlockIndexOutOfRange;
    }
    proof = MerkleProof{};
    proof.data_block_index = block_idx;
    proof.steps.reserve(layout.levels.size());

    uint64_t slot_index = block_idx;
    size_t leaf = layout.levels.size() - 1u;
    for (size_t step_index = 0; step_index < layout.levels.size();
         ++step_index) {
        size_t level_index = leaf - step_index;
        const TreeLevel& level = layout.levels[level_index];
        uint64_t block_in_level =
            slot_index / uint64_t(layout.hashes_per_block);
        uint64_t slot = slot_index % uint64_t(layout.hashes_per_block);
        ProofStep path_step;
        path_step.hash_block_index = level.start_block + block_in_level;
        path_step.slot_index = slot;
        proof.steps.push_back(path_step);
        slot_index = block_in_level;
    }
    return Status::Ok;
}

inline Status verifyInclusionPath(BlockReader& reader,
                                  const SuperblockInfo& info,
                                  const TreeLayout& layout,
                                  const ImageLayout& extents,
                                  const MerkleProof& proof,
                                  const VerifyOptions& options) noexcept {
    if (options.expected_root == nullptr ||
        options.expected_root_size != layout.digest_size) {
        return Status::InvalidArgument;
    }
    if (proof.data_block_index >= info.data_blocks ||
        proof.steps.size() != layout.levels.size()) {
        return Status::InvalidArgument;
    }
    Status extent_status = validateExtents(extents.data, extents.hash);
    if (extent_status != Status::Ok) {
        return extent_status;
    }

    detail::VerifyContext ctx;
    ctx.reader = &reader;
    ctx.info = &info;
    ctx.layout = &layout;
    ctx.extents = &extents;
    Status salt_status = detail::resolve_salt(info, options, ctx);
    if (salt_status != Status::Ok) {
        return salt_status;
    }

    uint8_t block[MAX_BLOCK_SIZE];
    uint8_t scratch[MAX_BLOCK_SIZE];
    uint8_t current[Sha512::DIGEST_SIZE];
    const size_t ds = layout.digest_size;

    Status data_status =
        detail::hash_data_block(ctx, proof.data_block_index, scratch,
                                current);
    if (data_status != Status::Ok) {
        return data_status;
    }

    for (size_t step_index = 0; step_index < proof.steps.size(); ++step_index) {
        const ProofStep& step = proof.steps[step_index];
        size_t level_index = layout.levels.size() - 1u - step_index;
        const TreeLevel& level =
            layout.levels[level_index];
        if (step.slot_index >= uint64_t(layout.hashes_per_block)) {
            return Status::InvalidArgument;
        }
        if (step.hash_block_index < level.start_block) {
            return Status::InvalidArgument;
        }
        uint64_t block_in_level =
            step.hash_block_index - level.start_block;
        if (block_in_level >= level.block_count) {
            return Status::InvalidArgument;
        }
        Status read_status =
            detail::read_hash_block(ctx, level_index, block_in_level, block);
        if (read_status != Status::Ok) {
            return read_status;
        }
        Status mismatch = (step_index == 0u) ? Status::DataBlockMismatch
                                             : Status::HashBlockMismatch;
        if (!detail::constant_time_equal(
                current, block + (size_t(step.slot_index) * ds), ds)) {
            return mismatch;
        }
        detail::salted_digest(info.algorithm, ctx.salt, ctx.salt_size, block,
                              size_t(info.hash_block_size),
                              info.hash_block_size, current);
    }

    if (!detail::constant_time_equal(current, options.expected_root, ds)) {
        return Status::RootDigestMismatch;
    }
    return Status::Ok;
}

}  // namespace dmverity

#endif  // DMVERITY_VERITY_IMPL_HPP
