#pragma once

#include "luks2_guard/sha256.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace luks2guard {

// LUKS2 on-disk constants.
//
// The binary header is one fixed 4096-byte sector (the packed
// `struct luks2_hdr_disk` of the LUKS2 on-disk format specification 1.1.x),
// immediately followed by the JSON metadata area. The primary copy lives at
// device offset 0 with magic "LUKS\xba\xbe"; the redundant secondary copy is
// located at offset hdr_size with magic "SKUL\xba\xbe" and its own
// hdr_offset field set to that same offset.
inline constexpr std::size_t kBinarySectorSize = 4096;
inline constexpr std::size_t kMagicLength = 6;

inline constexpr std::uint64_t kHeaderSizeMin = 16ULL * 1024ULL;        // 16 KiB
inline constexpr std::uint64_t kHeaderSizeMax = 4ULL * 1024ULL * 1024ULL; // 4 MiB

inline constexpr std::size_t kOffsetMagic = 0;
inline constexpr std::size_t kOffsetVersion = 6;       // uint16 LE, must be 2
inline constexpr std::size_t kOffsetHdrSize = 8;       // uint64 LE
inline constexpr std::size_t kOffsetSeqid = 16;        // uint64 LE
inline constexpr std::size_t kOffsetLabel = 24;        // char[48]
inline constexpr std::size_t kLabelLength = 48;
inline constexpr std::size_t kOffsetChecksumAlg = 72; // char[32]
inline constexpr std::size_t kChecksumAlgLength = 32;
inline constexpr std::size_t kOffsetSalt = 104;        // uint8[64]
inline constexpr std::size_t kSaltLength = 64;
inline constexpr std::size_t kOffsetUuid = 168;        // char[40]
inline constexpr std::size_t kUuidLength = 40;
inline constexpr std::size_t kOffsetSubsystem = 208;   // char[48]
inline constexpr std::size_t kSubsystemLength = 48;
inline constexpr std::size_t kOffsetHdrOffset = 256;    // uint64 LE
inline constexpr std::size_t kOffsetReservedPadding = 264; // char[184]
inline constexpr std::size_t kReservedPaddingLength = 184;
inline constexpr std::size_t kOffsetChecksum = 448;    // uint8[64]
inline constexpr std::size_t kChecksumLength = 64;
inline constexpr std::size_t kOffsetSectorPadding = 512; // char[3584]

inline constexpr std::uint16_t kLuks2Version = 2;

// Magic bytes: "LUKS" followed by 0xBA 0xBE (primary) and "SKUL" (secondary).
extern const std::array<std::uint8_t, kMagicLength> kMagicPrimary;
extern const std::array<std::uint8_t, kMagicLength> kMagicBackup;

// Security policy thresholds. Defaults enforce modern anti-brute-force
// parameters for the keyslot KDF and an allowlist of encryption suites.
struct Policy {
    // Argon2id time cost (t_cost) minimum.
    std::uint32_t argon2id_min_time = 4;
    // Argon2id memory cost in KiB (m_cost) minimum: 256 MiB.
    std::uint64_t argon2id_min_memory_kib = 256ULL * 1024ULL;
    // Strict JSON parser nesting limit.
    std::size_t max_json_depth = 32;
    // LUKS2 string-encoded uint64 fields (seen in some serializations) are
    // accepted in addition to JSON numbers.
    bool accept_string_integers = true;
};

struct HeaderInfo {
    std::uint64_t base_offset = 0;
    bool is_backup = false;

    bool magic_ok = false;
    std::uint16_t version = 0;
    bool version_ok = false;

    std::uint64_t hdr_size = 0;
    bool hdr_size_valid = false;

    std::uint64_t seqid = 0;

    std::string label;
    std::string checksum_alg;
    std::array<std::uint8_t, kSaltLength> salt{};
    std::string uuid;
    std::string subsystem;

    std::uint64_t hdr_offset = 0;
    bool hdr_offset_ok = false;

    // Raw 64-byte on-disk csum field (SHA-256 digest in the first 32 bytes,
    // zero padded per the LUKS2 specification).
    std::array<std::uint8_t, kChecksumLength> checksum{};
    // Recomputed SHA-256 digest of the zeroed binary sector plus JSON area.
    std::array<std::uint8_t, 32> checksum_digest{};
    bool checksum_computed = false;
    bool checksum_valid = false;
};

struct KeyslotInfo {
    std::string id;
    std::string type;

    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint64_t end = 0;
    bool interval_valid = false;

    std::uint64_t key_size = 0;

    std::string kdf_type;
    std::uint64_t kdf_time = 0;
    std::uint64_t kdf_memory_kib = 0;
    std::uint64_t kdf_threads = 0;
    std::string kdf_hash;
    std::uint64_t kdf_iterations = 0;
};

struct SegmentInfo {
    std::string id;
    std::string type;

    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint64_t end = 0;
    bool dynamic = false;
    bool interval_valid = false;

    std::string encryption;
    std::uint64_t key_size = 0;
};

// A physical disk interval [offset, end), end exclusive.
struct RegionInfo {
    std::string label;
    std::uint64_t offset = 0;
    std::uint64_t end = 0;
};

struct VerifyResult {
    // True exactly when no hard errors were recorded.
    bool valid = false;

    std::vector<std::string> errors;
    std::vector<std::string> warnings;

    HeaderInfo primary;
    HeaderInfo backup;
    bool backup_present = false;

    std::vector<KeyslotInfo> keyslots;
    std::vector<SegmentInfo> segments;
    std::vector<RegionInfo> regions;

    std::size_t digest_count = 0;
    std::size_t token_count = 0;
    std::uint64_t config_json_size = 0;
    bool config_json_size_present = false;
};

// Computes the LUKS2 header checksum: SHA-256 over the full 4096-byte binary
// sector with the 64-byte csum field (offsets 448..511) logically zeroed,
// followed by the JSON metadata area bytes.
std::array<std::uint8_t, 32> computeHeaderChecksum(
    const std::uint8_t binary_sector[kBinarySectorSize],
    const std::uint8_t* json_area, std::size_t json_area_length);

// Verifies a LUKS2 metadata prefix held in memory.
//
// `data` must cover the primary binary sector/JSON area and the complete
// secondary copy (i.e. at least 2 * hdr_size bytes for a valid header). Only
// metadata bytes are read; keyslot/segment binary payloads are not required.
// `volume_size` is the total size of the backing volume in bytes and is used
// for the global bounds/overlap audit (pass the real device/file size).
//
// This function never throws for malformed input: every problem is reported in
// the returned VerifyResult::errors.
VerifyResult verifyMetadata(const std::uint8_t* data, std::size_t length,
                            std::uint64_t volume_size,
                            const Policy& policy = Policy{});

// Reads a LUKS2 image/device prefix from a file path and verifies it. The
// file size is used as the volume size unless `volume_size_override` is
// non-zero (useful for metadata-prefix fixtures and tests).
VerifyResult verifyFile(const std::string& path,
                        const Policy& policy = Policy{},
                        std::uint64_t volume_size_override = 0);

// Human-readable rendering of a VerifyResult (used by the CLI and tests).
std::string formatReport(const VerifyResult& result);

} // namespace luks2guard
