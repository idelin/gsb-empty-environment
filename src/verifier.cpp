#include "btrfs_guard/btrfs_guard.hpp"

#include "btrfs_format.hpp"
#include "byte_codec.hpp"
#include "checksums.hpp"
#include "chunk_map.hpp"
#include "codes.hpp"
#include "image_source.hpp"
#include "tree_walker.hpp"

#include <array>
#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace btrfs_guard {

namespace {

using namespace btrfs_guard::fmt;

void addFinding(Report& report, const char* code, const char* stage,
                std::string message, std::uint64_t offset = 0) {
    report.findings.push_back(
        Finding{code, stage, std::move(message), offset});
}

Report runVerification(ImageSource& image) {
    Report report;
    Stats& stats = report.stats;
    stats.image_bytes = image.size();

    if (image.size() < kSuperblockPhysical + kSuperblockSize) {
        addFinding(report, codes::kImageTooSmall, "image",
                   "image is " + std::to_string(image.size()) +
                       " bytes; the primary superblock at 0x10000 needs "
                       "bytes through 0x10FFF",
                   kSuperblockPhysical);
        return report;
    }

    std::vector<std::uint8_t> superblock(kSuperblockSize);
    if (!image.readAt(kSuperblockPhysical, superblock.data(),
                      superblock.size())) {
        addFinding(report, codes::kImageIo, "image",
                   "failed to read the primary superblock",
                   kSuperblockPhysical);
        return report;
    }

    const codec::ByteSpan sb(superblock.data(), superblock.size());
    std::array<std::uint8_t, 16> fs_uuid{};
    std::uint64_t root_bytenr = 0;
    std::uint64_t chunk_root_bytenr = 0;
    std::uint32_t sectorsize = 0;
    std::uint32_t nodesize = 0;
    std::uint32_t sys_array_size = 0;
    std::uint16_t csum_type = 0;
    std::uint8_t root_level = 0;
    std::uint8_t chunk_root_level = 0;

    const std::uint8_t* uuid_ptr = nullptr;
    if (!sb.bytes(kSbFsUuid, fs_uuid.size(), uuid_ptr) ||
        !sb.le64(kSbRoot, root_bytenr) ||
        !sb.le64(kSbChunkRoot, chunk_root_bytenr) ||
        !sb.le32(kSbSectorsize, sectorsize) ||
        !sb.le32(kSbNodesize, nodesize) ||
        !sb.le32(kSbSysChunkArraySize, sys_array_size) ||
        !sb.le16(kSbCsumType, csum_type) ||
        !sb.u8(kSbRootLevel, root_level) ||
        !sb.u8(kSbChunkRootLevel, chunk_root_level)) {
        addFinding(report, codes::kImageIo, "superblock",
                   "superblock field extraction failed");
        return report;
    }
    std::memcpy(fs_uuid.data(), uuid_ptr, fs_uuid.size());

    stats.sectorsize = sectorsize;
    stats.nodesize = nodesize;
    stats.csum_type = csum_type;
    stats.sys_chunk_array_size = sys_array_size;

    bool superblock_fatal = false;

    const std::uint8_t* magic_ptr = nullptr;
    if (!sb.bytes(kSuperblockMagicOffset, kMagicSize, magic_ptr) ||
        std::memcmp(magic_ptr, kSuperblockMagic, kMagicSize) != 0) {
        addFinding(report, codes::kSbMagic, "superblock",
                   "invalid Btrfs magic at 0x10040 (expected _BHRfS_M)",
                   kSuperblockPhysical + kSuperblockMagicOffset);
        superblock_fatal = true;
    }

    const bool nodesize_ok =
        codec::isPowerOfTwo(nodesize) && nodesize >= kMinBlockSize &&
        nodesize <= kMaxBlockSize;
    if (!nodesize_ok) {
        addFinding(report, codes::kSbNodesize, "superblock",
                   "nodesize " + std::to_string(nodesize) +
                       " is not a power of two in [4096, 65536]",
                   kSuperblockPhysical + kSbNodesize);
        superblock_fatal = true;
    }

    const bool sectorsize_ok =
        codec::isPowerOfTwo(sectorsize) && sectorsize >= kMinBlockSize &&
        sectorsize <= kMaxBlockSize;
    if (!sectorsize_ok) {
        addFinding(report, codes::kSbSectorsize, "superblock",
                   "sectorsize " + std::to_string(sectorsize) +
                       " is not a power of two in [4096, 65536]",
                   kSuperblockPhysical + kSbSectorsize);
        superblock_fatal = true;
    }

    if (nodesize_ok && sectorsize_ok && nodesize < sectorsize) {
        addFinding(report, codes::kSbGeometry, "superblock",
                   "nodesize " + std::to_string(nodesize) +
                       " is smaller than sectorsize " +
                       std::to_string(sectorsize),
                   kSuperblockPhysical + kSbNodesize);
        superblock_fatal = true;
    }

    if (sys_array_size > kMaxSysChunkArraySize) {
        addFinding(report, codes::kSbSysArraySize, "superblock",
                   "sys_chunk_array_size " +
                       std::to_string(sys_array_size) +
                       " exceeds 2048",
                   kSuperblockPhysical + kSbSysChunkArraySize);
        superblock_fatal = true;
    }

    if (csum_type != 0U && csum_type != 2U) {
        addFinding(report, codes::kSbCsumType, "superblock",
                   "unsupported checksum type " +
                       std::to_string(csum_type) +
                       " (only CRC32C=0 and SHA-256=2 are implemented)",
                   kSuperblockPhysical + kSbCsumType);
        superblock_fatal = true;
    }

    if (csum_type == 0U || csum_type == 2U) {
        std::uint8_t digest[kCsumSize] = {};
        checksum::computeDigest(
            csum_type, superblock.data() + kSuperblockCsumStart,
            kSuperblockCsumEnd - kSuperblockCsumStart, digest);
        if (!checksum::constantTimeEqual(digest,
                                         superblock.data() + kSbCsum,
                                         kCsumSize)) {
            addFinding(report, codes::kSbCsum, "superblock",
                       "superblock checksum mismatch over bytes [0x20,0x1000)",
                       kSuperblockPhysical + kSbCsum);
            superblock_fatal = true;
        }
    }

    if (superblock_fatal) {
        return report;
    }

    // Stage 2: bootstrap mapping from the superblock system chunk array.
    ChunkMap chunk_map(image.size());
    const std::uint8_t* array = superblock.data() + kSbSysChunkArray;
    const std::size_t array_size = static_cast<std::size_t>(sys_array_size);
    std::size_t position = 0;
    while (position < array_size) {
        if (array_size - position < kDiskKeySize + kChunkFixedSize) {
            addFinding(report, codes::kSysArrayTruncated, "chunk-map",
                       "system chunk array entry at offset " +
                           std::to_string(position) + " is truncated",
                       kSuperblockPhysical + kSbSysChunkArray + position);
            return report;
        }

        const std::uint8_t* entry = array + position;
        const std::uint8_t key_type = entry[kKeyType];
        const std::uint64_t key_logical = codec::loadLe64(entry + kKeyOffset);
        if (key_type != kKeyTypeChunkItem) {
            addFinding(report, codes::kSysArrayKeyType, "chunk-map",
                       "system chunk array contains unexpected key type " +
                           std::to_string(static_cast<unsigned>(key_type)) +
                           " at offset " + std::to_string(position),
                       kSuperblockPhysical + kSbSysChunkArray + position);
            return report;
        }

        const std::uint8_t* chunk_bytes = entry + kDiskKeySize;
        Chunk chunk;
        chunk.logical_start = key_logical;
        chunk.length = codec::loadLe64(chunk_bytes + kChunkLength);
        chunk.stripe_length =
            codec::loadLe64(chunk_bytes + kChunkStripeLen);
        chunk.type_flags = codec::loadLe64(chunk_bytes + kChunkType);
        chunk.num_stripes =
            codec::loadLe16(chunk_bytes + kChunkNumStripes);
        chunk.sub_stripes =
            codec::loadLe16(chunk_bytes + kChunkSubStripes);

        const std::size_t stripe_bytes =
            static_cast<std::size_t>(chunk.num_stripes) * kStripeSize;
        if (kDiskKeySize + kChunkFixedSize + stripe_bytes >
            array_size - position) {
            addFinding(report, codes::kSysArrayTruncated, "chunk-map",
                       "system chunk array stripe array overruns entry",
                       kSuperblockPhysical + kSbSysChunkArray + position);
            return report;
        }

        chunk.stripes.resize(
            static_cast<std::size_t>(chunk.num_stripes));
        for (std::size_t i = 0; i < chunk.stripes.size(); ++i) {
            const std::uint8_t* stripe_bytes_ptr =
                chunk_bytes + kChunkFixedSize + i * kStripeSize;
            chunk.stripes[i].devid =
                codec::loadLe64(stripe_bytes_ptr + kStripeDevid);
            chunk.stripes[i].physical_offset =
                codec::loadLe64(stripe_bytes_ptr + kStripePhysicalOffset);
        }
        chunk.from_sys_array = true;

        MapError map_error;
        if (!chunk_map.insert(chunk, map_error)) {
            addFinding(report, map_error.code.c_str(), "chunk-map",
                       map_error.message, map_error.offset);
            return report;
        }
        stats.sys_chunk_entries += 1;
        position += kDiskKeySize + kChunkFixedSize + stripe_bytes;
    }

    if (chunk_map.size() == 0) {
        addFinding(report, codes::kSysArrayEmpty, "chunk-map",
                   "sys_chunk_array contains no usable chunk mapping",
                   kSuperblockPhysical + kSbSysChunkArray);
        return report;
    }

    // Shared DFS color map so cycles/shared blocks are detected across the
    // chunk tree and the root tree as well.
    std::unordered_map<std::uint64_t, std::uint8_t> color;
    color.reserve(256);

    WalkConfig chunk_walk{image, fs_uuid.data(), nodesize, csum_type,
                          chunk_map, report, stats, color, true};
    walkTree(chunk_root_bytenr, chunk_root_level, chunk_walk);

    WalkConfig root_walk{image, fs_uuid.data(), nodesize, csum_type,
                         chunk_map, report, stats, color, false};
    walkTree(root_bytenr, root_level, root_walk);

    stats.chunk_mappings = chunk_map.size();
    report.accepted = report.findings.empty();
    return report;
}

} // namespace

Report verifyBuffer(const std::uint8_t* data, std::size_t size) {
    BufferImage image(data, size);
    return runVerification(image);
}

Report verifyFile(const std::string& path) {
    std::string error;
    std::unique_ptr<FileImage> file = FileImage::open(path, error);
    if (!file) {
        throw std::runtime_error("btrfs_guard: cannot open image '" + path +
                                 "': " + error);
    }
    return runVerification(*file);
}

bool approveFile(const std::string& path, std::string* reason) {
    try {
        const Report report = verifyFile(path);
        if (!report.accepted && reason != nullptr &&
            !report.findings.empty()) {
            *reason = report.findings.front().toText();
        }
        return report.accepted;
    } catch (const std::exception& error) {
        if (reason != nullptr) {
            *reason = error.what();
        }
        return false;
    }
}

} // namespace btrfs_guard
