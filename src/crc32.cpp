#include "rar5guard/rar5_guard.h"

#include <array>

namespace rar5guard {

namespace {

constexpr std::array<std::uint32_t, 256> BuildCrcTable() {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0; i < table.size(); ++i) {
    std::uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) {
      const std::uint32_t mask = (crc & 1U) ? 0xFFFFFFFFU : 0U;
      crc = (crc >> 1) ^ (0xEDB88320U & mask);
    }
    table[i] = crc;
  }
  return table;
}

constexpr auto kCrcTable = BuildCrcTable();

}  // namespace

std::uint32_t Crc32(const std::uint8_t* data, std::size_t size,
                    std::uint32_t crc) {
  std::uint32_t value = crc ^ 0xFFFFFFFFU;
  for (std::size_t i = 0; i < size; ++i) {
    const std::uint8_t byte = data[i];
    const std::uint32_t index = (value ^ byte) & 0xFFU;
    value = kCrcTable[static_cast<std::size_t>(index)] ^ (value >> 8);
  }
  return value ^ 0xFFFFFFFFU;
}

const char* StatusName(AuditStatus status) {
  switch (status) {
    case AuditStatus::kOk:
      return "Ok";
    case AuditStatus::kTruncated:
      return "Truncated";
    case AuditStatus::kBadSignature:
      return "BadSignature";
    case AuditStatus::kVintTooLong:
      return "VintTooLong";
    case AuditStatus::kVintOverflow:
      return "VintOverflow";
    case AuditStatus::kVintTruncated:
      return "VintTruncated";
    case AuditStatus::kVintNotCanonical:
      return "VintNotCanonical";
    case AuditStatus::kHeaderCrcMismatch:
      return "HeaderCrcMismatch";
    case AuditStatus::kUnknownBlockType:
      return "UnknownBlockType";
    case AuditStatus::kBadHeaderFlags:
      return "BadHeaderFlags";
    case AuditStatus::kExtraAreaOutOfRange:
      return "ExtraAreaOutOfRange";
    case AuditStatus::kExtraAreaMalformed:
      return "ExtraAreaMalformed";
    case AuditStatus::kDataSizeOverflow:
      return "DataSizeOverflow";
    case AuditStatus::kMissingEndOfArchive:
      return "MissingEndOfArchive";
    case AuditStatus::kPathTraversal:
      return "PathTraversal";
    case AuditStatus::kAbsolutePath:
      return "AbsolutePath";
    case AuditStatus::kAdsInjection:
      return "AdsInjection";
    case AuditStatus::kIllegalControlChar:
      return "IllegalControlChar";
    case AuditStatus::kAmbiguousName:
      return "AmbiguousName";
    case AuditStatus::kRedirEscape:
      return "RedirEscape";
    case AuditStatus::kRedirMalformed:
      return "RedirMalformed";
    case AuditStatus::kBombRatioExceeded:
      return "BombRatioExceeded";
    case AuditStatus::kBombTotalExceeded:
      return "BombTotalExceeded";
    case AuditStatus::kDataCrcMismatch:
      return "DataCrcMismatch";
  }
  return "Unknown";
}

}  // namespace rar5guard
