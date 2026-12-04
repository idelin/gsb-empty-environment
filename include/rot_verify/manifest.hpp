#pragma once

#include "rot_verify/error.hpp"
#include "rot_verify/span.hpp"

#include <cstdint>
#include <vector>

namespace rot_verify {

// Build a little-endian uint32 magic whose in-memory bytes are a,b,c,d.
constexpr uint32_t fourcc_le(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

// Wire format v1 constants. All multi-byte fields are little-endian.
inline constexpr uint32_t kManifestStructVersion = 1;
inline constexpr uint32_t kManifestHeaderSize = 64;
inline constexpr uint32_t kExtensionEntrySize = 16;

// Stage magics, distinct for the three manifest-bearing boot stages.
inline constexpr uint32_t kMagicRomExt = fourcc_le('R', 'E', 'X', 'T');
inline constexpr uint32_t kMagicFmc = fourcc_le('F', 'M', 'C', '1');
inline constexpr uint32_t kMagicRt = fourcc_le('R', 'T', 'M', '1');

// Load order rank: ROM_EXT and FMC are alternative first stages after ROM
// (rank 1); RT is the final runtime stage (rank 2).
enum class StageKind : uint8_t {
    RomExt = 0,
    Fmc = 1,
    Rt = 2,
};

const char* stage_kind_name(StageKind stage) noexcept;
bool stage_kind_from_magic(uint32_t magic, StageKind& stage) noexcept;
uint32_t stage_rank(StageKind stage) noexcept;

// Known extension types understood by this admission library.
enum ExtensionType : uint32_t {
    kExtTypeDiceBinding = 1,  // DICE/CDI binding metadata
    kExtTypeDebugPolicy = 2,  // debug / lifecycle policy descriptor
};

inline constexpr uint32_t kExtensionFlagCritical = 0x1u;
inline constexpr uint32_t kExtensionFlagKnownMask = kExtensionFlagCritical;

// Lifecycle encoding used by the manifest lifecycle mask and OTP policy.
enum class Lifecycle : uint8_t {
    Dev = 0,
    Prod = 1,
    Rma = 2,
};

inline constexpr uint32_t kLifecycleBitDev = 1u << 0;
inline constexpr uint32_t kLifecycleBitProd = 1u << 1;
inline constexpr uint32_t kLifecycleBitRma = 1u << 2;
inline constexpr uint32_t kLifecycleMaskAll =
    kLifecycleBitDev | kLifecycleBitProd | kLifecycleBitRma;

uint32_t lifecycle_bit(Lifecycle lifecycle) noexcept;
const char* lifecycle_name(Lifecycle lifecycle) noexcept;

struct Extension {
    uint32_t type = 0;
    uint32_t flags = 0;
    uint32_t offset = 0;
    uint32_t length = 0;
    bool critical = false;
};

// Decoded, validated manifest metadata. Owns only the extension table; the
// caller retains the original image bytes for digesting and code extraction.
struct Manifest {
    StageKind stage = StageKind::Fmc;
    uint32_t magic = 0;
    uint32_t struct_version = 0;
    uint32_t length = 0;
    uint32_t signed_region_offset = 0;
    uint32_t code_start = 0;
    uint32_t code_end = 0;
    uint32_t entry_point = 0;
    uint32_t security_version = 0;
    uint32_t key_id = 0;
    uint32_t lifecycle_mask = 0;
    uint32_t header_flags = 0;
    uint32_t ext_table_offset = 0;
    uint32_t ext_count = 0;
    uint32_t ext_table_bytes = 0;
    std::vector<Extension> extensions;
};

struct ParseOptions {
    // On-chip image quota in bytes; Manifest.length must not exceed it.
    uint32_t max_image_bytes = UINT32_MAX;
};

// Decode and fully arbitrate one manifest image. No crypto is performed here.
// The returned Result carries a Manifest only when every structural, boundary
// and extension-table invariant holds.
Result<Manifest> parse_manifest(ByteSpan image, uint32_t max_image_bytes);
Result<Manifest> parse_manifest(ByteSpan image, const ParseOptions& options);

// Little-endian accessors used by the parser and by host-side image builders.
uint32_t load_le32(const uint8_t* pointer) noexcept;
void store_le32(uint8_t* pointer, uint32_t value) noexcept;

// Field offsets of the fixed 64-byte little-endian header (v1).
namespace manifest_header {
inline constexpr std::size_t kMagic = 0;
inline constexpr std::size_t kStructVersion = 4;
inline constexpr std::size_t kLength = 8;
inline constexpr std::size_t kSignedRegionOffset = 12;
inline constexpr std::size_t kCodeStart = 16;
inline constexpr std::size_t kCodeEnd = 20;
inline constexpr std::size_t kEntryPoint = 24;
inline constexpr std::size_t kSecurityVersion = 28;
inline constexpr std::size_t kKeyId = 32;
inline constexpr std::size_t kLifecycleMask = 36;
inline constexpr std::size_t kExtTableOffset = 40;
inline constexpr std::size_t kExtCount = 44;
inline constexpr std::size_t kExtTableBytes = 48;
inline constexpr std::size_t kHeaderSize = 52;
inline constexpr std::size_t kHeaderFlags = 56;
inline constexpr std::size_t kReserved = 60;
}  // namespace manifest_header

namespace extension_entry {
inline constexpr std::size_t kType = 0;
inline constexpr std::size_t kFlags = 4;
inline constexpr std::size_t kOffset = 8;
inline constexpr std::size_t kLength = 12;
}  // namespace extension_entry

}  // namespace rot_verify
