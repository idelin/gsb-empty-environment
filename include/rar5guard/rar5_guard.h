#ifndef RAR5GUARD_RAR5_GUARD_H
#define RAR5GUARD_RAR5_GUARD_H

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace rar5guard {

// RAR 5.0 signature: 52 61 72 21 1A 07 01 00 ("Rar!\x1A\x07\x01\x00").
constexpr unsigned char kSignatureSize = 8;
constexpr unsigned char kRar5Signature[kSignatureSize] = {
    0x52, 0x61, 0x72, 0x21, 0x1a, 0x07, 0x01, 0x00};

// Outcome of an audit. Everything other than kOk means the archive must be
// rejected; the enum value identifies the exact policy violation.
enum class AuditStatus {
  kOk = 0,
  kTruncated,          // Input ends while more header/data bytes are needed.
  kBadSignature,       // The stream does not start with the RAR5 signature.
  kVintTooLong,        // A VINT spans more than 10 bytes.
  kVintOverflow,       // A 10-byte VINT overflows 64 bits.
  kVintTruncated,      // A VINT continuation bit promises another missing byte.
  kVintNotCanonical,   // A VINT uses a non-minimal (non-shortest) encoding.
  kHeaderCrcMismatch,  // Recomputed header CRC32 differs from HeaderCRC32.
  kUnknownBlockType,   // Header type is outside the 1..5 RAR5 range.
  kBadHeaderFlags,     // Reserved header flag bits are set.
  kExtraAreaOutOfRange,   // ExtraAreaSize reaches beyond the header region.
  kExtraAreaMalformed,    // An extra-area TLV cannot be parsed.
  kDataSizeOverflow,      // Header plus data size overflows the stream.
  kMissingEndOfArchive,   // The stream ends before a Type 5 block.
  kPathTraversal,         // ".." parent directory component in a name.
  kAbsolutePath,          // Leading slash/backslash or drive letter prefix.
  kAdsInjection,          // NTFS alternate data stream colon in a name.
  kIllegalControlChar,    // NUL or other ASCII control character in a name.
  kAmbiguousName,         // Duplicate canonical name (space/dot/CVE-2023-38831).
  kRedirEscape,           // Redirection target resolves outside the root.
  kRedirMalformed,        // REDIR extra record cannot be decoded.
  kBombRatioExceeded,     // UnpackedSize / DataSize above the policy limit.
  kBombTotalExceeded,     // Sum of unpacked bytes above the policy limit.
  kDataCrcMismatch,       // Stored-file data CRC32 differs from DataCRC32.
};

const char* StatusName(AuditStatus status);

struct AuditPolicy {
  // Reject when UnpackedSize / DataSize (per file, method 0) exceeds this.
  std::uint64_t max_compression_ratio = 100;
  // Reject when the cumulative unpacked size of the archive exceeds this.
  std::uint64_t max_total_unpacked_bytes = 256ULL * 1024ULL * 1024ULL;
  // Verify the data CRC32 of stored (Method 0) files against DataCRC32.
  bool verify_stored_data_crc = true;
  // Reject VINTs that are not encoded in their shortest (canonical) form.
  bool require_canonical_vint = true;
};

enum class RedirKind {
  kNone = 0,
  kUnixSymlink = 1,
  kWindowsSymlink = 2,
  kWindowsJunction = 3,
  kHardLink = 4,
  kFileCopy = 5,
};

struct EntryInfo {
  std::string name;
  bool is_directory = false;
  std::uint64_t unpacked_size = 0;
  std::uint64_t data_size = 0;
  bool stored = false;
  RedirKind redir = RedirKind::kNone;
  std::string redir_target;
};

struct AuditReport {
  AuditStatus status = AuditStatus::kOk;
  std::vector<EntryInfo> entries;
  std::uint64_t total_unpacked = 0;
  std::size_t block_count = 0;
};

// Audit a complete in-memory RAR5 archive image.
AuditReport Audit(const std::uint8_t* data, std::size_t size,
                  const AuditPolicy& policy = AuditPolicy{});

AuditReport Audit(const std::vector<std::uint8_t>& data,
                  const AuditPolicy& policy = AuditPolicy{});

// Audit an archive whose bytes are read from a seekable input stream.
AuditReport Audit(std::istream& input,
                  const AuditPolicy& policy = AuditPolicy{});

// IEEE-802.3 CRC32 (poly 0xEDB88320 reflected, init/xorout 0xFFFFFFFF).
std::uint32_t Crc32(const std::uint8_t* data, std::size_t size,
                    std::uint32_t crc = 0);

}  // namespace rar5guard

#endif  // RAR5GUARD_RAR5_GUARD_H
