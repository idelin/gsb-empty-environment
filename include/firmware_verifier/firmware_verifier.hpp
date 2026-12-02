#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fwverify {

inline constexpr std::size_t SHA256_DIGEST_SIZE = 32;
using Sha256Digest = std::array<std::uint8_t, SHA256_DIGEST_SIZE>;

// The host supplies the cryptographic primitive. The verifier itself stays
// dependent only on the C++17 standard library and never links OpenSSL.
using Sha256Callback =
    std::function<bool(const std::uint8_t* data, std::size_t size,
                      Sha256Digest& digest)>;

struct ImageView {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;

  ImageView() = default;
  ImageView(const std::vector<std::uint8_t>& image)
      : data(image.data()), size(image.size()) {}
  ImageView(const std::uint8_t* pointer, std::size_t length)
      : data(pointer), size(length) {}
};

// Wire-layout constants for the auditable FPT/CPD/MN2 slice accepted by this
// library. All multi-byte integers are little-endian.
inline constexpr std::array<char, 4> FPT_MAGIC = {'$', 'F', 'P', 'T'};
inline constexpr std::array<char, 4> CPD_MAGIC = {'$', 'C', 'P', 'D'};
inline constexpr std::array<char, 4> MN2_MAGIC = {'$', 'M', 'N', '2'};

inline constexpr std::size_t FPT_CANDIDATE_OFFSET_COUNT = 2;
inline constexpr std::size_t FPT_CANDIDATE_OFFSETS[FPT_CANDIDATE_OFFSET_COUNT] = {
    0x00U, 0x10U};

inline constexpr std::size_t FPT_HEADER_SIZE = 32;
inline constexpr std::size_t FPT_ENTRY_SIZE = 32;
inline constexpr std::uint8_t FPT_HEADER_VERSION = 1;

// The low byte of FPT entry type_flags is the partition type. The upper bytes
// are host-defined flags and do not change code-partition detection.
inline constexpr std::uint32_t FPT_TYPE_MASK = 0x000000FFU;
inline constexpr std::uint32_t FPT_PARTITION_CODE = 0x00000001U;
inline constexpr std::uint32_t FPT_FLAG_READ_ONLY = 0x00000100U;

inline constexpr std::size_t CPD_HEADER_SIZE = 32;
inline constexpr std::size_t CPD_ENTRY_SIZE = 32;
inline constexpr std::uint8_t CPD_HEADER_VERSION = 1;

// CPD offset word: bits 0..24 are the partition-relative byte offset and
// bits 25..31 are the seven compression/Huffman flag bits.
inline constexpr std::uint32_t CPD_OFFSET_MASK = 0x01FFFFFFU;
inline constexpr std::uint32_t CPD_COMPRESSION_FLAG_SHIFT = 25U;
inline constexpr std::uint32_t CPD_COMPRESSION_FLAG_MASK = 0x7FU;

enum class CpdEntryRole : std::uint32_t {
  Executable = 1,
  Manifest = 2,
  Metadata = 3,
};

inline constexpr std::size_t MN2_HEADER_SIZE = 32;
inline constexpr std::size_t MN2_RECORD_NAME_SIZE = 12;
inline constexpr std::size_t MN2_HASH_RECORD_SIZE = 48;
inline constexpr std::uint32_t MN2_MANIFEST_VERSION = 2;

enum class IssueCode {
  None = 0,
  ImageEmpty,
  FptMagicNotFound,
  FptHeaderTruncated,
  FptHeaderLengthInvalid,
  FptUnsupportedVersion,
  FptChecksumMismatch,
  FptEntryTableTruncated,
  FptEntryCountOverflow,
  FptRangeWrap,
  FptRangeOutOfImage,
  FptPartitionOverlap,
  CodePartitionMissing,
  CpdMagicNotFound,
  CpdHeaderTruncated,
  CpdHeaderLengthInvalid,
  CpdUnsupportedVersion,
  CpdChecksumMismatch,
  CpdEntryTableTruncated,
  CpdEntryCountOverflow,
  CpdEntryLayoutInvalid,
  CpdModuleOutOfPartition,
  CpdModuleOverlap,
  CpdDuplicateModuleName,
  Mn2MagicNotFound,
  Mn2HeaderTruncated,
  Mn2HeaderLayoutInvalid,
  Mn2HashTableTruncated,
  Mn2RecordLengthInvalid,
  Mn2DuplicateName,
  Mn2UnlistedExecutable,
  Mn2MissingManifestRecord,
  Mn2HashMismatch,
  Sha256CallbackMissing,
  Sha256CallbackFailed,
};

struct Issue {
  IssueCode code = IssueCode::None;
  std::string message;
  std::size_t offset = 0;
};

struct FptHeaderInfo {
  std::size_t offset = 0;
  std::array<char, 4> magic{};
  std::uint32_t entry_count = 0;
  std::uint8_t header_version = 0;
  std::uint8_t header_length = 0;
  std::uint8_t checksum = 0;
  // Residue of the complete header-length byte sum modulo 256. Zero means
  // the stored checksum makes the arithmetic check pass.
  std::uint8_t checksum_residue = 0;
  bool checksum_valid = false;
};

struct FptEntryInfo {
  std::size_t index = 0;
  std::array<char, 4> name_bytes{};
  std::string name;
  std::uint32_t offset = 0;
  std::uint32_t length = 0;
  std::uint32_t type_flags = 0;
  bool is_code = false;
  std::uint64_t end_offset = 0;
  bool range_valid = false;
};

struct CpdHeaderInfo {
  std::size_t offset = 0;
  std::array<char, 4> magic{};
  std::uint32_t entry_count = 0;
  std::uint8_t header_version = 0;
  std::uint8_t header_length = 0;
  std::uint8_t checksum = 0;
  std::uint8_t checksum_residue = 0;
  bool checksum_valid = false;
};

struct CpdModuleInfo {
  std::size_t index = 0;
  std::array<char, MN2_RECORD_NAME_SIZE> name_bytes{};
  std::string name;
  std::uint32_t raw_offset_flags = 0;
  std::uint32_t relative_offset = 0;
  std::uint32_t compression_flags = 0;
  std::uint32_t length = 0;
  CpdEntryRole role = CpdEntryRole::Executable;
  std::uint64_t absolute_offset = 0;
  std::uint64_t end_offset = 0;
  bool range_within_partition = false;
};

struct Mn2RecordInfo {
  std::size_t offset = 0;
  std::string name;
  std::uint32_t record_length = 0;
  Sha256Digest expected_sha256{};
  bool length_valid = false;
};

struct Mn2ManifestInfo {
  std::size_t offset = 0;
  std::array<char, 4> magic{};
  std::uint32_t version = 0;
  std::uint32_t record_count = 0;
  std::uint32_t hash_table_offset = 0;
  std::uint32_t record_size = 0;
  std::uint32_t hash_table_length = 0;
  std::uint32_t flags = 0;
  std::vector<Mn2RecordInfo> records;
  bool structurally_valid = false;
};

struct CodePartitionReport {
  FptEntryInfo partition;
  bool cpd_present = false;
  CpdHeaderInfo cpd;
  std::vector<CpdModuleInfo> modules;
  bool manifest_present = false;
  Mn2ManifestInfo manifest;
};

struct VerificationOptions {
  bool verify_fpt_checksum = true;
  bool verify_cpd_checksum = true;
  bool verify_manifest_hashes = true;
  bool require_code_partition = true;
};

struct VerificationReport {
  bool valid = false;
  std::size_t fpt_offset = 0;
  FptHeaderInfo fpt;
  std::vector<FptEntryInfo> partitions;
  std::vector<CodePartitionReport> code_partitions;
  std::vector<Issue> issues;
  std::vector<std::string> warnings;

  bool has_issue(IssueCode code) const;
  std::vector<std::string> issue_messages() const;
};

// Parses and authenticates one complete SPI flash image slice. The callback is
// invoked only for executable CPD ranges whose bytes are safely in bounds.
VerificationReport verifyImage(ImageView image,
                               const Sha256Callback& sha256 = {},
                               const VerificationOptions& options = {});

// Convenience overload for callers that already own a contiguous image.
VerificationReport verifyImage(const std::vector<std::uint8_t>& image,
                               const Sha256Callback& sha256 = {},
                               const VerificationOptions& options = {});

// Small helpers exposed for host tooling and targeted tests.
std::uint8_t arithmeticChecksumResidue(const std::uint8_t* bytes,
                                        std::size_t length);
std::string fixedNameToString(const std::array<char, 4>& name);
std::string fixedNameToString(const std::array<char, MN2_RECORD_NAME_SIZE>& name);

}  // namespace fwverify
