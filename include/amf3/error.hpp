#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace amf3 {

/// AMF3 type marker bytes (Adobe AMF 3 specification + Flash 10 additions).
/// Unscoped fixed-underlying enum so marker values convert directly to bytes
/// while still supporting the Marker::Name qualified spelling.
enum Marker : std::uint8_t {
  Undefined = 0x00,
  Null = 0x01,
  False = 0x02,
  True = 0x03,
  Integer = 0x04,   ///< U29 wire encoding, interpreted as signed 29-bit two's complement
  Double = 0x05,
  String = 0x06,
  XmlDocument = 0x07,
  Date = 0x08,
  Array = 0x09,
  Object = 0x0A,
  Xml = 0x0B,
  ByteArray = 0x0C,
  VectorInt = 0x0D,
  VectorUInt = 0x0E,
  VectorDouble = 0x0F,
  VectorObject = 0x10,
  Dictionary = 0x11,
};

constexpr bool is_known_marker(std::uint8_t byte) noexcept {
  return byte <= 0x11;
}

/// The three per-top-level-message reference tables mandated by the audit engine.
enum class TableId : std::uint8_t {
  String = 0,  ///< interned UTF-8 strings (keys, names, class names, string values)
  Object = 1,  ///< shared table for every complex value (object/array/date/...)
  Traits = 2,  ///< object trait descriptions (class name + sealed member names)
};

/// Hard nesting ceiling. A 129th nested composite is rejected; 128 levels are allowed.
inline constexpr std::uint32_t kMaxNestingDepth = 128;

/// Largest legal inline string/byte length: U29 length field is 28 bits.
inline constexpr std::uint64_t kMaxPayloadLength = (1ull << 28) - 1;  // 268435455

inline constexpr std::uint32_t kNoIndex = 0xFFFFFFFFu;

enum class ErrorCode : std::uint16_t {
  Ok = 0,
  EmptyStream,            ///< zero bytes: no top-level message exists
  TruncatedMessage,       ///< EOF inside a message (distinguishes empty stream/string)
  IllegalMarker,           ///< byte outside 0x00..0x11 at a value position
  ReferenceOutOfRange,    ///< reference index >= current table size
  NestingLimitExceeded,   ///< more than kMaxNestingDepth nested composites
  InvalidUtf8,            ///< malformed UTF-8 string/XML payload
  ExternalizableUndeclared, ///< externalizable object without a registered handler
  PayloadLengthLimit,     ///< configured safety cap exceeded
  NoRecoveryBoundary,     ///< resynchronization scan found no legal next boundary
  InternalError,
};

const char* error_code_name(ErrorCode code) noexcept;

/// Precise diagnostic. All offsets are absolute 0-based offsets in the input stream.
struct Diagnostic {
  ErrorCode code = ErrorCode::Ok;
  std::uint64_t offset = 0;            ///< primary precise offset (marker / bad byte / header)
  std::uint64_t detail_offset = 0;     ///< secondary offset (e.g. invalid UTF-8 byte)
  TableId table = TableId::Object;    ///< table involved for reference errors
  std::uint32_t index = kNoIndex;      ///< offending reference index
  std::uint8_t marker = 0;             ///< marker byte observed
  std::string class_name;              ///< externalizable / object class context
  std::string message;                ///< human readable, ASCII-safe English text

  std::string format() const;
};

struct RecoveryRecord {
  Diagnostic error;
  std::uint64_t scan_start = 0;       ///< first byte scanned for a boundary
  std::uint64_t resume_offset = 0;     ///< accepted next top-level message start
  std::uint64_t skipped_bytes = 0;    ///< resume_offset - error boundary region
};

class ExternalizableHandler;

/// Decoder tuning. Defaults implement the strict audit policy from the task spec.
struct Options {
  /// Maximum allowed composite nesting depth (task requirement: 128).
  std::uint32_t max_nesting_depth = kMaxNestingDepth;

  /// Maximum materialized string/XML payload length. The wire maximum is 256 MiB.
  std::uint64_t max_string_bytes = kMaxPayloadLength;

  /// Enforce strict Unicode UTF-8 (reject overlong/surrogate/out-of-range).
  bool strict_utf8 = true;

  /// Externalizable class handlers keyed by fully qualified class name.
  /// With an empty registry every externalizable object is intercepted with
  /// ErrorCode::ExternalizableUndeclared (the required default audit policy).
  std::map<std::string, std::shared_ptr<ExternalizableHandler>> externalizable;

  /// If true, decode_buffer()/decode_chunks() resynchronize after errors instead
  /// of stopping at the first failure. The streaming decode_source() path always
  /// stops at the first ParseError and returns the Diagnostic to the caller.
  bool recover = false;
};

/// Exception used internally to unwind a single malformed top-level message.
/// It is caught at message/session boundaries; it never crosses the public API
/// of the one-shot helpers (which return DecodeResult).
class ParseError : public std::exception {
public:
  explicit ParseError(Diagnostic diagnostic) : diag_(std::move(diagnostic)) {
    what_ = diag_.format();
  }

  const Diagnostic& diagnostic() const noexcept { return diag_; }
  const char* what() const noexcept override { return what_.c_str(); }

private:
  Diagnostic diag_;
  std::string what_;
};

/// Build a diagnostic with the common fields filled.
Diagnostic make_diagnostic(ErrorCode code, std::uint64_t offset, std::string message);

inline const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::EmptyStream: return "EmptyStream";
    case ErrorCode::TruncatedMessage: return "TruncatedMessage";
    case ErrorCode::IllegalMarker: return "IllegalMarker";
    case ErrorCode::ReferenceOutOfRange: return "ReferenceOutOfRange";
    case ErrorCode::NestingLimitExceeded: return "NestingLimitExceeded";
    case ErrorCode::InvalidUtf8: return "InvalidUtf8";
    case ErrorCode::ExternalizableUndeclared: return "ExternalizableUndeclared";
    case ErrorCode::PayloadLengthLimit: return "PayloadLengthLimit";
    case ErrorCode::NoRecoveryBoundary: return "NoRecoveryBoundary";
    case ErrorCode::InternalError: return "InternalError";
  }
  return "Unknown";
}

inline Diagnostic make_diagnostic(ErrorCode code, std::uint64_t offset,
                                 std::string message) {
  Diagnostic diagnostic;
  diagnostic.code = code;
  diagnostic.offset = offset;
  diagnostic.detail_offset = offset;
  diagnostic.message = std::move(message);
  return diagnostic;
}

inline std::string Diagnostic::format() const {
  std::string text = std::string(error_code_name(code)) + " at offset " +
                     std::to_string(offset);
  if (index != kNoIndex) {
    text += " (table=";
    switch (table) {
      case TableId::String: text += "string"; break;
      case TableId::Object: text += "object"; break;
      case TableId::Traits: text += "traits"; break;
    }
    text += ", index=" + std::to_string(index) + ")";
  }
  if (marker != 0 || code == ErrorCode::IllegalMarker) {
    static const char hex[] = "0123456789abcdef";
    text += " marker=0x";
    text.push_back(hex[marker >> 4]);
    text.push_back(hex[marker & 0x0F]);
  }
  if (!class_name.empty()) text += " class='" + class_name + "'";
  if (!message.empty()) {
    text += ": ";
    text += message;
  }
  return text;
}

}  // namespace amf3
