#pragma once

#include "apkguard/issue.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace apkguard {

constexpr uint32_t kLfhSignature = 0x04034b50u;    // "PK\x03\x04"
constexpr uint32_t kCdSignature = 0x02014b50u;     // "PK\x01\x02"
constexpr uint32_t kEocdSignature = 0x06054b50u;   // "PK\x05\x06"
constexpr uint32_t kZip64EocdLocatorSignature = 0x07064b50u;  // "PK\x06\x07"
constexpr uint32_t kZip64EocdSignature = 0x06064b50u;         // "PK\x06\x06"

constexpr size_t kEocdFixedSize = 22;
constexpr size_t kLfhFixedSize = 30;
constexpr size_t kCdFixedSize = 46;
constexpr uint32_t kZip32Sentinel = 0xffffffffu;

struct EocdRecord {
  size_t offset = 0;
  uint16_t diskNumber = 0;
  uint16_t cdStartDisk = 0;
  uint16_t entriesOnDisk = 0;
  uint16_t totalEntries = 0;
  uint32_t cdSize = 0;
  uint32_t cdOffset = 0;
  uint16_t commentLength = 0;
  std::vector<uint8_t> comment;
};

struct ZipEntryInfo {
  std::string name;  // Raw name bytes (UTF-8 when general-purpose flag 11 is set).

  // Central directory fields.
  uint16_t versionMadeBy = 0;
  uint16_t versionNeeded = 0;
  uint16_t flags = 0;
  uint16_t compressionMethod = 0;
  uint16_t modTime = 0;
  uint16_t modDate = 0;
  uint32_t crc32 = 0;
  uint32_t compressedSize = 0;
  uint32_t uncompressedSize = 0;
  uint16_t nameLength = 0;
  uint16_t extraLength = 0;
  uint16_t commentLength = 0;
  uint16_t diskStart = 0;
  uint16_t internalAttributes = 0;
  uint32_t externalAttributes = 0;
  uint32_t localHeaderOffset = 0;
  std::vector<uint8_t> extra;
  std::vector<uint8_t> comment;

  // Local file header fields (must match the CD fields above).
  uint16_t lfhVersionNeeded = 0;
  uint16_t lfhFlags = 0;
  uint16_t lfhCompressionMethod = 0;
  uint32_t lfhCrc32 = 0;
  uint32_t lfhCompressedSize = 0;
  uint32_t lfhUncompressedSize = 0;
  uint16_t lfhNameLength = 0;
  uint16_t lfhExtraLength = 0;

  size_t lfhOffset = 0;
  size_t lfhHeaderSize = 0;  // 30 + name length + extra length
  size_t dataOffset = 0;
  bool lfhPresent = false;
  bool lfhMatchesCd = false;
};

struct ZipStructure {
  size_t fileSize = 0;
  EocdRecord eocd;
  bool eocdLocated = false;
  size_t cdOffset = 0;
  size_t cdEnd = 0;
  std::vector<ZipEntryInfo> entries;
  bool startsWithLocalFileHeader = false;
  size_t firstLocalHeaderOffset = 0;
};

// Finds every occurrence of `signature` (stored little-endian) in the buffer.
std::vector<size_t> findSignatureOccurrences(const uint8_t* data, size_t size,
                                             uint32_t signature);

// Strictly locates the authoritative EOCD. A candidate is accepted only when
// its comment length makes the record end exactly at EOF and its declared CD
// offset/size are consistent with a Central Directory immediately preceding
// the EOCD. Forged EOCD signatures inside the real comment are reported.
bool locateEocd(const uint8_t* data, size_t size, EocdRecord& out,
                 IssueList& issues);

// Parses the Central Directory and every referenced Local File Header and runs
// the full structural integrity cross-check suite (offset-0 LFH, LFH/CD field
// equality, bounds, duplicate names). Returns false when the structure is not
// trustworthy; all findings are appended to `issues`.
bool parseZipStructure(const uint8_t* data, size_t size, ZipStructure& zip,
                       IssueList& issues);

// Returns true when `name` is exactly one of the Android-critical entries.
bool isCriticalZipEntryName(const std::string& name);

}  // namespace apkguard
