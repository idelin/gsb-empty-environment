#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace arsc_guard {

inline constexpr std::uint16_t kResTableType = 0x0002U;
inline constexpr std::uint16_t kResStringPoolType = 0x0001U;
inline constexpr std::uint16_t kResTablePackageType = 0x0200U;
inline constexpr std::uint16_t kResTableTypeType = 0x0201U;
inline constexpr std::uint16_t kResTableTypeSpecType = 0x0202U;

inline constexpr std::uint32_t kNoEntry = 0xFFFFFFFFU;
inline constexpr std::uint32_t kUtf8Flag = 0x00000100U;
inline constexpr std::uint8_t kResValueTypeString = 0x03U;
inline constexpr std::uint16_t kResTableEntryFlagComplex = 0x0001U;
inline constexpr std::uint32_t kStringPoolSpanEnd = 0xFFFFFFFFU;

enum class ErrorCode {
  kNone = 0,
  kNullInput,
  kFileError,
  kTruncated,
  kInvalidChunkHeader,
  kChunkOutOfBounds,
  kInvalidChunkType,
  kUnknownPackageChunk,
  kInvalidTableHeader,
  kHiddenTrailingData,
  kInvalidPackageCount,
  kMissingGlobalStringPool,
  kDuplicateGlobalStringPool,
  kPackageCountMismatch,
  kInvalidPackageHeader,
  kInvalidPackageId,
  kInvalidPackageName,
  kInvalidPackageStringPoolOffset,
  kInvalidStringPoolHeader,
  kInvalidStringPoolLayout,
  kStringOffsetOutOfBounds,
  kInvalidStringLengthPrefix,
  kMissingStringTerminator,
  kInvalidUtf8String,
  kInvalidUtf16String,
  kStyleSpanOutOfBounds,
  kStyleSpanWithoutTerminator,
  kInvalidStyleSpanReference,
  kInvalidTypeSpecHeader,
  kInvalidTypeChunkHeader,
  kInvalidTypeConfig,
  kInvalidEntryOffset,
  kEntryOutOfBounds,
  kOverlappingEntries,
  kInvalidEntryHeader,
  kInvalidKeyIndex,
  kInvalidResValue,
  kInvalidResourceValueString,
  kInvalidMapEntry,
  kDuplicateTypeConfig,
};

struct Error {
  ErrorCode code = ErrorCode::kNone;
  std::uint64_t offset = 0;
  std::string message;

  explicit operator bool() const noexcept { return code != ErrorCode::kNone; }
};

struct StyleSpan {
  std::uint32_t style_index = 0;
  std::uint32_t name_index = 0;
  std::uint32_t first_char = 0;
  std::uint32_t last_char = 0;
};

struct StringPoolInfo {
  std::uint32_t flags = 0;
  bool utf8 = false;
  std::uint32_t string_count = 0;
  std::uint32_t style_count = 0;
  std::vector<std::string> strings;
  std::vector<StyleSpan> spans;
};

struct ResourceValue {
  std::uint16_t size = 0;
  std::uint8_t data_type = 0;
  std::uint32_t data = 0;
};

struct MapEntry {
  std::uint32_t name = 0;
  ResourceValue value;
};

struct ResourceEntry {
  std::uint32_t index = 0;
  std::uint16_t flags = 0;
  std::uint32_t key_index = 0;
  bool complex = false;
  std::uint32_t parent = 0;
  ResourceValue value;
  std::vector<MapEntry> maps;
};

struct TypeSpecInfo {
  std::uint8_t id = 0;
  std::uint32_t entry_count = 0;
  std::vector<std::uint32_t> flags;
};

struct TypeInfo {
  std::uint8_t id = 0;
  std::uint8_t flags = 0;
  std::uint32_t entry_count = 0;
  std::uint32_t entries_start = 0;
  std::vector<std::uint8_t> config;
  std::vector<ResourceEntry> entries;
};

struct PackageInfo {
  std::uint32_t id = 0;
  std::string name;
  StringPoolInfo type_strings;
  StringPoolInfo key_strings;
  std::vector<TypeSpecInfo> type_specs;
  std::vector<TypeInfo> types;
};

struct TableInfo {
  StringPoolInfo global_strings;
  std::vector<PackageInfo> packages;
};

struct ParseResult {
  bool ok = false;
  Error error;
  TableInfo table;
};

// Parses an in-memory resources.arsc image. The input is borrowed only for the
// duration of the call; all reported strings and values are copied.
ParseResult Parse(const void* data, std::size_t size);

// Convenience wrapper for callers that already have a file path. The parser
// itself never touches the filesystem.
ParseResult ParseFile(const std::string& path);

}  // namespace arsc_guard
