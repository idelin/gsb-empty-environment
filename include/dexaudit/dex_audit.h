#ifndef DEXAUDIT_DEX_AUDIT_H
#define DEXAUDIT_DEX_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dexaudit {

inline constexpr std::size_t kDexHeaderSize = 112U;
inline constexpr std::uint32_t kDexEndianTag = 0x12345678U;
inline constexpr std::size_t kDexMagicSize = 8U;
inline constexpr std::size_t kMaxDiagnostics = 512U;

std::uint32_t adler32(const std::uint8_t* data, std::size_t size) noexcept;

struct Sha1Digest {
  std::array<std::uint8_t, 20U> bytes{};

  bool operator==(const Sha1Digest& other) const noexcept {
    return bytes == other.bytes;
  }
  bool operator!=(const Sha1Digest& other) const noexcept {
    return !(*this == other);
  }
};

Sha1Digest sha1(const std::uint8_t* data, std::size_t size) noexcept;

enum class Leb128Status : std::uint8_t {
  Ok = 0,
  Truncated,
  TooLong,
  Overflow,
};

struct Uleb128Result {
  std::uint32_t value{0U};
  std::size_t bytes_consumed{0U};
  Leb128Status status{Leb128Status::Truncated};

  bool ok() const noexcept { return status == Leb128Status::Ok; }
};

struct Sleb128Result {
  std::int32_t value{0};
  std::size_t bytes_consumed{0U};
  Leb128Status status{Leb128Status::Truncated};

  bool ok() const noexcept { return status == Leb128Status::Ok; }
};

Uleb128Result decode_uleb128(const std::uint8_t* data, std::size_t size) noexcept;
Sleb128Result decode_sleb128(const std::uint8_t* data, std::size_t size) noexcept;

const char* leb128_status_name(Leb128Status status) noexcept;

enum class ErrorCode : std::uint16_t {
  TruncatedInput = 0,
  BadMagic,
  UnsupportedDexVersion,
  BadEndianTag,
  BadHeaderSize,
  FileSizeMismatch,
  BadChecksum,
  BadSignature,
  BadLinkSection,
  BadDataSection,
  MisalignedOffset,
  TableCountOverflow,
  TableOutOfBounds,
  TableOverlap,
  BadMapList,
  MapOutOfBounds,
  DuplicateMapType,
  MapHeaderMismatch,
  MapListMismatch,
  SectionOutOfData,
  SectionOverlap,
  InvalidLeb128,
  InvalidMutf8,
  StringLengthMismatch,
  InvalidStringData,
  InvalidIndex,
  BadClassData,
  BadCodeItem,
  RegisterSizeMismatch,
  InsnsOutOfBounds,
  BadTryItem,
  BadExceptionHandler,
  DiagnosticLimit,
};

const char* error_code_name(ErrorCode code) noexcept;

struct Diagnostic {
  ErrorCode code{ErrorCode::TruncatedInput};
  std::size_t offset{0U};
  std::string message;
};

struct AuditResult {
  std::vector<Diagnostic> diagnostics;
  bool diagnostics_truncated{false};

  bool ok() const noexcept { return diagnostics.empty(); }

  bool contains(ErrorCode code) const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
      if (diagnostic.code == code) {
        return true;
      }
    }
    return false;
  }
};

AuditResult audit_dex(const std::uint8_t* data, std::size_t size);
AuditResult audit_dex(const std::vector<std::uint8_t>& data);

}  // namespace dexaudit

#endif
