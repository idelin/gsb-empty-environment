// dmverity
//
// Header-only verification library for Linux dm-verity v1 (format version 1,
// hash type 1) images.  It parses the on-disk superblock, reconstructs the
// standard Merkle-tree disk layout, recomputes salted SHA-256/SHA-512
// digests, verifies the root digest and audits single data blocks through
// their Merkle inclusion paths.
//
// The library performs no dynamic allocation in its hot verification path,
// uses no third-party dependencies and never throws.

#ifndef DMVERITY_VERITY_HPP
#define DMVERITY_VERITY_HPP

#include "dmverity/sha2.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dmverity {

// On-disk size and fixed field layout of the dm-verity v1 superblock.
constexpr size_t SUPERBLOCK_SIZE = 512;
constexpr size_t MAGIC_SIZE = 8;
constexpr size_t UUID_SIZE = 16;
constexpr size_t ALGORITHM_FIELD_SIZE = 32;
constexpr size_t SALT_MAX_SIZE = 256;
constexpr uint32_t SUPPORTED_VERSION = 1;
constexpr uint32_t SUPPORTED_HASH_TYPE = 1;
constexpr uint32_t MIN_BLOCK_SIZE = 512;
constexpr uint32_t MAX_BLOCK_SIZE = 65536;

// Little-endian field offsets of the kernel UAPI struct verity_sb.  The
// 8-byte magic prefix occupies bytes [0, 8).
constexpr size_t OFF_VERSION = 8;
constexpr size_t OFF_HASH_TYPE = 12;
constexpr size_t OFF_UUID = 16;
constexpr size_t OFF_ALGORITHM = 32;
constexpr size_t OFF_DATA_BLOCK_SIZE = 64;
constexpr size_t OFF_HASH_BLOCK_SIZE = 68;
constexpr size_t OFF_DATA_BLOCKS = 72;
constexpr size_t OFF_SALT_SIZE = 80;
constexpr size_t OFF_PAD = 82;
constexpr size_t PAD_SIZE = 6;
constexpr size_t OFF_DATA_AREA_START = 88;
constexpr size_t OFF_HASH_AREA_START = 96;
constexpr size_t OFF_PAD2 = 104;
constexpr size_t PAD2_SIZE = 40;
constexpr size_t OFF_SALT = 144;
constexpr size_t RESERVED_REGION_START = OFF_SALT + SALT_MAX_SIZE;  // 400

// Result / attack classification.  Every failure maps to a distinct status so
// that release gates can tell corruption from structural attack attempts.
enum class Status {
    Ok = 0,
    InvalidArgument,
    InvalidMagic,
    UnsupportedVersion,
    UnsupportedHashType,
    InvalidAlgorithm,
    InvalidBlockSize,
    InvalidDataBlocks,
    SaltSizeOutOfRange,
    ReservedRegionNonZero,
    Overflow,
    RegionOverlap,
    ReadFailed,
    NonZeroPadding,
    DataBlockMismatch,
    HashBlockMismatch,
    RootDigestMismatch,
    BlockIndexOutOfRange,
    SaltMismatch
};

const char* statusString(Status status) noexcept;

enum class HashAlgorithm { Sha256, Sha512 };

size_t digestSize(HashAlgorithm algorithm) noexcept;
const char* algorithmName(HashAlgorithm algorithm) noexcept;

// Parsed and validated superblock fields.
struct SuperblockInfo {
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    std::array<uint8_t, UUID_SIZE> uuid{};
    uint32_t data_block_size = 0;
    uint32_t hash_block_size = 0;
    uint64_t data_blocks = 0;
    uint16_t salt_size = 0;
    std::array<uint8_t, SALT_MAX_SIZE> salt{};
    uint64_t data_block_relative = 0;
    uint64_t hash_block_relative = 0;
};

// One level of the Merkle tree.  Level 0 is the root; the last level is the
// leaf layer whose slots hash data blocks.
struct TreeLevel {
    uint64_t digest_count = 0;     // Number of valid digest slots on the level.
    uint64_t block_count = 0;      // Hash blocks backing the level.
    uint64_t start_block = 0;      // Offset from hash area start, hash blocks.
};

struct TreeLayout {
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    uint32_t data_block_size = 0;
    uint32_t hash_block_size = 0;
    uint64_t data_blocks = 0;
    size_t digest_size = 0;
    size_t hashes_per_block = 0;
    uint64_t total_hash_blocks = 0;
    uint64_t total_hash_bytes = 0;
    std::vector<TreeLevel> levels;
};

// Physical byte range covered by the data area or hash area.
struct ImageExtent {
    uint64_t byte_offset = 0;
    uint64_t byte_length = 0;
};

struct ImageLayout {
    ImageExtent data;
    ImageExtent hash;
};

// Expected root digest and, optionally, an externally provisioned salt.
struct VerifyOptions {
    const uint8_t* expected_root = nullptr;
    size_t expected_root_size = 0;
    const uint8_t* expected_salt = nullptr;  // Null => use superblock salt.
    size_t expected_salt_size = 0;
};

// Abstract block source.  Implementations back a contiguous image, an io_uring
// storage driver, a network fetch pipeline, and so on.
class BlockReader {
public:
    virtual ~BlockReader() = default;

    // Reads exactly size bytes at byte_offset into out.  Returns false on any
    // short read or underlying I/O failure.
    virtual bool read(uint64_t byte_offset, uint8_t* out, size_t size) = 0;
};

// BlockReader over a single in-memory image buffer.
class MemoryBlockReader final : public BlockReader {
public:
    MemoryBlockReader(const uint8_t* image, size_t image_size) noexcept
        : image_(image), image_size_(image_size) {}

    bool read(uint64_t byte_offset, uint8_t* out, size_t size) override {
        if (byte_offset > image_size_ || size > image_size_ - byte_offset) {
            return false;
        }
        std::memcpy(out, image_ + byte_offset, size);
        return true;
    }

private:
    const uint8_t* image_;
    size_t image_size_;
};

// Parses and validates the 512-byte superblock.
Status parseSuperblock(const uint8_t superblock[SUPERBLOCK_SIZE],
                       SuperblockInfo& info) noexcept;

// Computes hashes_per_block, every tree level and the exact on-disk offsets of
// the standard dm-verity Merkle layout.  All arithmetic is overflow checked.
Status computeTreeLayout(const SuperblockInfo& info,
                         TreeLayout& layout) noexcept;

// Rejects overlapping/overflowing data and hash extents.
Status validateExtents(const ImageExtent& data,
                       const ImageExtent& hash) noexcept;

// Full bottom-up verification of every data and hash block.
Status verifyImage(BlockReader& reader, const SuperblockInfo& info,
                   const TreeLayout& layout, const ImageLayout& extents,
                   const VerifyOptions& options) noexcept;

// Fast verification of one data block through its Merkle inclusion path.
Status verifyDataBlock(BlockReader& reader, const SuperblockInfo& info,
                       const TreeLayout& layout, const ImageLayout& extents,
                       uint64_t block_idx,
                       const VerifyOptions& options) noexcept;

// One hop on a data block's inclusion path: a parent hash block and the slot
// index within it that holds the digest of the child block/hash block.
struct ProofStep {
    uint64_t hash_block_index = 0;  // Hash-block index relative to hash area.
    uint64_t slot_index = 0;
};

struct MerkleProof {
    uint64_t data_block_index = 0;
    std::vector<ProofStep> steps;  // Leaf step first, root step last.
};

// Builds the inclusion path descriptor for a data block (no I/O).
Status buildInclusionPath(const TreeLayout& layout, uint64_t block_idx,
                          MerkleProof& proof) noexcept;

// Verifies a previously constructed inclusion path against stored blocks.
Status verifyInclusionPath(BlockReader& reader, const SuperblockInfo& info,
                           const TreeLayout& layout,
                           const ImageLayout& extents,
                           const MerkleProof& proof,
                           const VerifyOptions& options) noexcept;

}  // namespace dmverity

#include "dmverity/verity_impl.hpp"

#endif  // DMVERITY_VERITY_HPP
