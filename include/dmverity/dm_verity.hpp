// SPDX-License-Identifier: MIT
//
// dm_verity.hpp - Offline integrity verification gateway for Linux dm-verity
// partition images.
//
// Embeddable C++17 static library interface. Zero third-party dependencies:
// SHA-256 and SHA-512 are implemented from scratch (FIPS 180-4).
//
// Scope:
//   - Strict parsing and security baseline validation of the binary
//     dm-verity superblock.
//   - Exact multi-level salted Merkle tree geometry recomputation and
//     end-to-end verification.
//   - Logarithmic single-block verification path with precise tamper
//     localization.
//   - Optional Reed-Solomon FEC parameter boundary audit.

#ifndef DMVERITY_DM_VERITY_HPP
#define DMVERITY_DM_VERITY_HPP

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace dmverity {

// On-disk superblock size in bytes. The canonical kernel struct
// (struct dm_verity_sb in include/uapi/linux/dm-verity.h) is 600 bytes with
// the full 256-byte salt; it is always embedded starting at the first sector
// of the hash area. The security gateway requires at least one full sector
// (512 bytes) of superblock material and permits the 600-byte layout when a
// large salt does not fit inside the first sector.
constexpr std::size_t kSuperblockSectorSize = 512;
constexpr std::size_t kSuperblockCanonicalSize = 600;

// Superblock field offsets and sizes (little-endian on disk).
constexpr std::size_t kSbOffsetMagic = 0;
constexpr std::size_t kSbMagicSize = 8;
constexpr std::size_t kSbOffsetVersion = 8;
constexpr std::size_t kSbOffsetHashType = 12;
constexpr std::size_t kSbOffsetUuid = 16;
constexpr std::size_t kSbUuidSize = 16;
constexpr std::size_t kSbOffsetAlgorithm = 32;
constexpr std::size_t kSbAlgorithmFieldSize = 32;
constexpr std::size_t kSbOffsetDataBlockSize = 64;
constexpr std::size_t kSbOffsetHashBlockSize = 68;
constexpr std::size_t kSbOffsetDataBlocks = 72;
constexpr std::size_t kSbOffsetSaltSize = 80;
constexpr std::size_t kSbOffsetSalt = 84;
constexpr std::size_t kSbMaxSaltSize = 256;
constexpr std::size_t kSbPaddingOffset = 338;
constexpr std::size_t kSbPaddingSize = 2;

constexpr std::uint32_t kSupportedVersion = 1;
constexpr std::uint32_t kMerkleHashType = 1;
constexpr std::uint32_t kMinBlockSize = 512;
constexpr std::uint32_t kMaxBlockSize = 65536;

enum class HashAlgorithm {
    Sha256,
    Sha512,
};

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    BufferTooSmall,
    BadMagic,
    UnsupportedVersion,
    UnsupportedHashType,
    UnsupportedAlgorithm,
    InvalidBlockSize,
    InvalidDataBlocks,
    DataSizeMismatch,
    MultiplicationOverflow,
    InvalidSalt,
    SuperblockResidue,
    HashesPerBlockTooSmall,
    HashImageTooSmall,
    HashImageSizeMismatch,
    HashBlockMismatch,
    PaddingPoison,
    RootDigestMismatch,
    InvalidRootDigest,
    InvalidFecParameter,
    FecRegionOverflow,
    FecRegionOverlap,
    BlockIndexOutOfRange,
};

// Precise tamper location. Levels follow the kernel convention:
// level 0 hashes the data blocks, level 1 hashes the level-0 tree blocks, ...
// and the root level is the top of the tree.
struct TamperLocation {
    int level = -1;                 // Tree level (0 = data-facing level).
    std::uint64_t tree_block = 0;   // Tree block index on that level.
    std::uint64_t slot_index = 0;   // Digest slot inside the parent block.
    std::uint64_t byte_offset = 0;  // Byte offset within hash_block_size.
    std::uint64_t child_block = 0;  // Child block covered by that digest.
};

struct DmvError {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
    TamperLocation location;

    explicit operator bool() const { return code != ErrorCode::Ok; }
};

struct Superblock {
    std::uint32_t version = 0;
    std::uint32_t hash_type = 0;
    std::array<uint8_t, 16> uuid{};
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    std::string algorithm_name;
    std::uint32_t data_block_size = 0;
    std::uint32_t hash_block_size = 0;
    std::uint64_t data_blocks = 0;
    std::vector<std::uint8_t> salt;
    std::size_t digest_size = 0;
    std::size_t raw_size = 0;  // Bytes consumed from the superblock buffer.
};

struct ParseOptions {
    // Reject any trailing bytes past the declared superblock layout.
    bool require_exact_buffer = true;
    // Production policy: reject salt_size == 0 (version-0 style no-salt).
    bool require_salt = true;
};

// Multi-level Merkle tree geometry, mirroring verity_hash_at_level().
struct TreeGeometry {
    std::uint64_t data_blocks = 0;
    std::size_t digest_size = 0;
    std::uint32_t hash_block_size = 0;
    std::uint64_t hashes_per_block = 0;
    int levels = 0;  // Number of tree levels (root level index + 1).
    // Number of hashed entities covered by each level: level 0 hashes the
    // data blocks (hashes_at_level[0] == data_blocks); level N hashes the
    // tree blocks of level N-1.
    std::vector<std::uint64_t> hashes_at_level;
    // Number of on-disk hash blocks stored at each level:
    // blocks_per_level[i] = ceil(hashes_at_level[i] / hashes_per_block).
    std::vector<std::uint64_t> blocks_per_level;  // Level index -> block count.
    std::uint64_t total_hash_blocks = 0;
    std::uint64_t total_hash_bytes = 0;

    int root_level() const { return levels - 1; }
};

struct ParseResult {
    Superblock superblock;
    TreeGeometry geometry;
    DmvError error;
};

// Optional Reed-Solomon FEC metadata. In the kernel table these are
// fec_blocks, fec_roots and fec_start; the superblock itself does not store
// them, hence the separate audit API.
struct FecParameters {
    std::uint64_t fec_blocks = 0;  // Number of FEC blocks (0 disables FEC).
    std::uint32_t fec_roots = 0;   // RS parity roots per FEC block.
    std::uint64_t fec_start = 0;   // Absolute block offset of the FEC area.
};

struct VerifyOptions {
    // Require hash_image.size() == total_hash_bytes. When false, the hash
    // image may contain trailing bytes (e.g. a larger partition payload).
    bool require_exact_hash_size = true;
    // Verify the unused tail/padding bytes of every hash block are all zero.
    bool verify_zero_padding = true;
};

// Parse and security-audit a raw superblock buffer. On success the result's
// error.code is ErrorCode::Ok and geometry is fully computed.
ParseResult parse_superblock(const std::uint8_t* raw, std::size_t raw_size,
                             const ParseOptions& options = {});

// Compute the Merkle tree geometry from validated superblock parameters.
DmvError compute_tree_geometry(std::uint64_t data_blocks,
                               HashAlgorithm algorithm,
                               std::uint32_t hash_block_size,
                               TreeGeometry& geometry);

// Full end-to-end verification of data image + hash image against the
// pinned root digest. Returns the first mismatch with precise location.
DmvError verify_image(const Superblock& superblock,
                      const TreeGeometry& geometry,
                      const std::uint8_t* data_image,
                      std::size_t data_image_size,
                      const std::uint8_t* hash_image,
                      std::size_t hash_image_size,
                      const std::vector<std::uint8_t>& expected_root,
                      const VerifyOptions& options = {});

// Logarithmic verification of a single data block along its Merkle path.
// Reads only the blocks on the path instead of the complete hash image.
DmvError verify_block_path(const Superblock& superblock,
                           const TreeGeometry& geometry,
                           const std::uint8_t* data_image,
                           std::size_t data_image_size,
                           const std::uint8_t* hash_image,
                           std::size_t hash_image_size,
                           std::uint64_t block_index,
                           const std::vector<std::uint8_t>& expected_root);

// Audit optional FEC parameters against the data/hash layout. Pass
// fec_blocks == 0 to explicitly disable FEC (always accepted).
DmvError audit_fec_parameters(const FecParameters& fec,
                              const TreeGeometry& geometry,
                              std::uint32_t data_block_size,
                              std::uint32_t hash_block_size,
                              std::uint64_t data_blocks);

// Returns true when value is a power of two within [512, 65536].
bool is_valid_block_size(std::uint32_t value);

// Returns true when a * b cannot be represented in uint64_t.
bool mul_overflows_u64(std::uint64_t a, std::uint64_t b);

std::size_t digest_size_for(HashAlgorithm algorithm);
const char* algorithm_name(HashAlgorithm algorithm);
const char* error_code_name(ErrorCode code);

// One-shot salted block digest: Hash(salt || data) using the selected
// algorithm, per the version-1 dm-verity specification.
std::vector<std::uint8_t> compute_digest(
    HashAlgorithm algorithm, const std::uint8_t* salt, std::size_t salt_size,
    const std::uint8_t* data, std::size_t data_size);

}  // namespace dmverity

#endif  // DMVERITY_DM_VERITY_HPP
