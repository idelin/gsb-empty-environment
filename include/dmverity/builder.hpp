// dmverity::buildVerityImage
//
// Optional image-construction helper for release pipelines and tests.  It
// builds a canonical single-file dm-verity v1 image:
//
//   [ 512-byte superblock ][ Merkle hash tree ][ data blocks ]
//
// The hash area starts at hash block 1 (block 0 is the superblock) and the
// root hash occupies that first hash block, with each lower tree level laid
// out contiguously down to the leaf layer immediately above the data area.

#ifndef DMVERITY_BUILDER_HPP
#define DMVERITY_BUILDER_HPP

#include "dmverity/verity.hpp"

#include <cstring>
#include <vector>

namespace dmverity {

struct BuildParams {
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    uint32_t data_block_size = 4096;
    uint32_t hash_block_size = 4096;
    uint64_t data_blocks = 0;
    const uint8_t* data = nullptr;  // data_blocks * data_block_size bytes.
    const uint8_t* salt = nullptr;
    size_t salt_size = 0;
    std::array<uint8_t, UUID_SIZE> uuid{};
};

struct BuiltImage {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> root_digest;
    ImageLayout layout{};
    SuperblockInfo superblock{};
    TreeLayout tree{};
};

namespace detail {

inline void builder_store_le16(uint8_t* p, uint16_t v) noexcept {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}

inline void builder_store_le32(uint8_t* p, uint32_t v) noexcept {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

inline void builder_store_le64(uint8_t* p, uint64_t v) noexcept {
    builder_store_le32(p, uint32_t(v));
    builder_store_le32(p + 4, uint32_t(v >> 32));
}

inline uint64_t align_up(uint64_t value, uint32_t alignment) noexcept {
    uint64_t mask = uint64_t(alignment) - 1u;
    return (value + mask) & ~mask;
}

}  // namespace detail

inline Status buildVerityImage(const BuildParams& params,
                               BuiltImage& out) noexcept {
    if (params.data == nullptr || params.data_blocks == 0u ||
        params.salt_size > SALT_MAX_SIZE) {
        return Status::InvalidArgument;
    }
    auto valid_block_size = [](uint32_t size) {
        return size >= MIN_BLOCK_SIZE && size <= MAX_BLOCK_SIZE &&
               detail::is_power_of_two(size);
    };
    if (!valid_block_size(params.data_block_size) ||
        !valid_block_size(params.hash_block_size)) {
        return Status::InvalidBlockSize;
    }

    SuperblockInfo info{};
    info.algorithm = params.algorithm;
    info.uuid = params.uuid;
    info.data_block_size = params.data_block_size;
    info.hash_block_size = params.hash_block_size;
    info.data_blocks = params.data_blocks;
    info.salt_size = uint16_t(params.salt_size);
    if (params.salt != nullptr && params.salt_size != 0u) {
        std::memcpy(info.salt.data(), params.salt, params.salt_size);
    }
    info.data_block_relative = 0;
    info.hash_block_relative = 1;

    TreeLayout layout{};
    Status layout_status = computeTreeLayout(info, layout);
    if (layout_status != Status::Ok) {
        return layout_status;
    }

    const uint64_t hbs = uint64_t(params.hash_block_size);
    const uint64_t dbs = uint64_t(params.data_block_size);

    uint64_t data_bytes;
    uint64_t hash_bytes;
    if (detail::mul_overflow(params.data_blocks, dbs, data_bytes) ||
        detail::mul_overflow(layout.total_hash_blocks, hbs, hash_bytes)) {
        return Status::Overflow;
    }

    // Hash area begins at hash block 1, i.e. immediately after the superblock.
    const uint64_t hash_byte_offset = hbs;
    uint64_t data_start = hash_byte_offset + hash_bytes;
    data_start = detail::align_up(data_start, params.data_block_size);
    uint64_t total_size;
    if (detail::add_overflow(data_start, data_bytes, total_size)) {
        return Status::Overflow;
    }

    std::vector<uint8_t> image(static_cast<size_t>(total_size), 0u);
    ImageLayout extents;
    extents.hash.byte_offset = hash_byte_offset;
    extents.hash.byte_length = hash_bytes;
    extents.data.byte_offset = data_start;
    extents.data.byte_length = data_bytes;
    std::memcpy(image.data() + static_cast<size_t>(data_start), params.data,
                static_cast<size_t>(data_bytes));

    const size_t ds = layout.digest_size;
    const size_t hpb = layout.hashes_per_block;
    const size_t leaf = layout.levels.size() - 1u;
    std::vector<uint8_t> digest(ds);

    // Leaf digests: Hash(salt || zero-padded data block).
    {
        const TreeLevel& level = layout.levels[leaf];
        for (uint64_t i = 0; i < params.data_blocks; ++i) {
            const uint8_t* data_block =
                params.data + static_cast<size_t>(i * dbs);
            detail::salted_digest(
                params.algorithm, info.salt.data(), info.salt_size,
                data_block, static_cast<size_t>(dbs),
                params.hash_block_size, digest.data());
            uint64_t block_in_level = i / uint64_t(hpb);
            size_t slot = size_t(i % uint64_t(hpb));
            uint64_t hash_index = level.start_block + block_in_level;
            uint64_t target =
                hash_byte_offset + hash_index * hbs + uint64_t(slot * ds);
            std::memcpy(image.data() + static_cast<size_t>(target),
                        digest.data(), ds);
        }
    }

    // Internal digests, from the level above the leaves up to the root.
    for (size_t level_index = leaf; level_index > 0u; --level_index) {
        const TreeLevel& child = layout.levels[level_index];
        const TreeLevel& parent = layout.levels[level_index - 1u];
        for (uint64_t cb = 0; cb < child.block_count; ++cb) {
            uint64_t child_index = child.start_block + cb;
            uint64_t child_offset = hash_byte_offset + child_index * hbs;
            const uint8_t* child_block =
                image.data() + static_cast<size_t>(child_offset);
            detail::salted_digest(
                params.algorithm, info.salt.data(), info.salt_size,
                child_block, static_cast<size_t>(hbs),
                params.hash_block_size, digest.data());
            uint64_t parent_block_in_level = cb / uint64_t(hpb);
            size_t slot = size_t(cb % uint64_t(hpb));
            uint64_t parent_index =
                parent.start_block + parent_block_in_level;
            uint64_t target =
                hash_byte_offset + parent_index * hbs + uint64_t(slot * ds);
            std::memcpy(image.data() + static_cast<size_t>(target),
                        digest.data(), ds);
        }
    }

    // Root digest = Hash(salt || root block).
    const uint8_t* root_block =
        image.data() + static_cast<size_t>(hash_byte_offset);
    std::vector<uint8_t> root(ds);
    detail::salted_digest(params.algorithm, info.salt.data(),
                          info.salt_size, root_block,
                          static_cast<size_t>(hbs),
                          params.hash_block_size, root.data());

    // Serialize the 512-byte superblock (all reserved bytes stay zero).
    uint8_t* sb = image.data();
    static const uint8_t magic[MAGIC_SIZE] = {'v', 'e', 'r', 'i',
                                              't', 'y', 0, 0};
    std::memcpy(sb, magic, MAGIC_SIZE);
    detail::builder_store_le32(sb + OFF_VERSION, SUPPORTED_VERSION);
    detail::builder_store_le32(sb + OFF_HASH_TYPE, SUPPORTED_HASH_TYPE);
    std::memcpy(sb + OFF_UUID, info.uuid.data(), UUID_SIZE);
    const char* name = algorithmName(params.algorithm);
    std::memcpy(sb + OFF_ALGORITHM, name, std::strlen(name) + 1u);
    detail::builder_store_le32(sb + OFF_DATA_BLOCK_SIZE,
                               params.data_block_size);
    detail::builder_store_le32(sb + OFF_HASH_BLOCK_SIZE,
                               params.hash_block_size);
    detail::builder_store_le64(sb + OFF_DATA_BLOCKS, params.data_blocks);
    detail::builder_store_le16(sb + OFF_SALT_SIZE, info.salt_size);
    detail::builder_store_le64(sb + OFF_DATA_AREA_START,
                               info.data_block_relative);
    detail::builder_store_le64(sb + OFF_HASH_AREA_START,
                               info.hash_block_relative);
    std::memcpy(sb + OFF_SALT, info.salt.data(), SALT_MAX_SIZE);

    out.bytes = std::move(image);
    out.root_digest = std::move(root);
    out.layout = extents;
    out.superblock = info;
    out.tree = layout;
    return Status::Ok;
}

}  // namespace dmverity

#endif  // DMVERITY_BUILDER_HPP
