#include "apkguard/zip.hpp"

#include "apkguard/byteio.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace apkguard {

namespace {

uint16_t loadU16(const uint8_t* p) {
  return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                               (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t loadU32(const uint8_t* p) { return readLeU32(p); }

bool signatureAt(const uint8_t* data, size_t size, size_t offset,
                 uint32_t signature) {
  if (offset > size || size - offset < 4) return false;
  return loadU32(data + offset) == signature;
}

std::vector<size_t> scanSignature(const uint8_t* data, size_t size,
                                   uint32_t signature) {
  std::vector<size_t> occurrences;
  if (size < 4 || data == nullptr) return occurrences;
  const uint8_t b0 = static_cast<uint8_t>(signature & 0xffu);
  const uint8_t b1 = static_cast<uint8_t>((signature >> 8) & 0xffu);
  const uint8_t b2 = static_cast<uint8_t>((signature >> 16) & 0xffu);
  const uint8_t b3 = static_cast<uint8_t>((signature >> 24) & 0xffu);
  for (size_t i = 0; i + 4 <= size; ++i) {
    if (data[i] == b0 && data[i + 1] == b1 && data[i + 2] == b2 &&
        data[i + 3] == b3) {
      occurrences.push_back(i);
    }
  }
  return occurrences;
}

void validateLocalHeader(const uint8_t* data, size_t size, ZipEntryInfo& entry,
                         IssueList& issues) {
  const size_t offset = entry.localHeaderOffset;
  entry.lfhOffset = offset;

  if (offset > size || size - offset < kLfhFixedSize) {
    issues.emplace_back(IssueCode::kLfhSignatureInvalid,
                        "LFH fixed record out of bounds for entry '" +
                            entry.name + "'",
                        Severity::kError, offset);
    return;
  }
  if (loadU32(data + offset) != kLfhSignature) {
    issues.emplace_back(IssueCode::kLfhSignatureInvalid,
                        "LFH signature mismatch for entry '" + entry.name +
                            "' at declared offset " + std::to_string(offset),
                        Severity::kError, offset);
    return;
  }

  ByteReader reader(data + offset, size - offset);
  uint32_t signature = 0;
  reader.readU32(signature);
  reader.readU16(entry.lfhVersionNeeded);
  reader.readU16(entry.lfhFlags);
  reader.readU16(entry.lfhCompressionMethod);
  uint16_t modTime = 0;
  uint16_t modDate = 0;
  reader.readU16(modTime);
  reader.readU16(modDate);
  reader.readU32(entry.lfhCrc32);
  reader.readU32(entry.lfhCompressedSize);
  reader.readU32(entry.lfhUncompressedSize);
  reader.readU16(entry.lfhNameLength);
  reader.readU16(entry.lfhExtraLength);

  if (!reader.ok()) {
    issues.emplace_back(IssueCode::kLfhSignatureInvalid,
                        "truncated LFH fixed record for entry '" + entry.name +
                            "'",
                        Severity::kError, offset);
    return;
  }

  entry.lfhHeaderSize =
      kLfhFixedSize + static_cast<size_t>(entry.lfhNameLength) +
      static_cast<size_t>(entry.lfhExtraLength);
  entry.dataOffset = offset + entry.lfhHeaderSize;
  entry.lfhPresent = true;

  std::string mismatches;

  if (entry.lfhNameLength != entry.nameLength) {
    mismatches += "filename-length;";
  } else {
    const uint8_t* namePointer = nullptr;
    if (reader.readBytes(entry.lfhNameLength, namePointer)) {
      if (std::memcmp(namePointer,
                      reinterpret_cast<const unsigned char*>(entry.name.data()),
                      entry.nameLength) != 0) {
        mismatches += "filename;";
      }
    } else {
      mismatches += "filename-truncated;";
    }
    if (!reader.skip(entry.lfhExtraLength)) {
      mismatches += "extra-truncated;";
    }
  }

  if (entry.lfhCompressionMethod != entry.compressionMethod) {
    mismatches += "compression-method;";
  }
  if (entry.lfhCrc32 != entry.crc32) {
    mismatches += "crc32;";
  }
  if (entry.lfhCompressedSize != entry.compressedSize) {
    mismatches += "compressed-size;";
  }
  if (entry.lfhUncompressedSize != entry.uncompressedSize) {
    mismatches += "uncompressed-size;";
  }

  const uint64_t dataEnd =
      static_cast<uint64_t>(entry.dataOffset) +
      static_cast<uint64_t>(entry.compressedSize);
  if (dataEnd > static_cast<uint64_t>(size)) {
    issues.emplace_back(IssueCode::kZipEntryBounds,
                        "entry '" + entry.name +
                            "' data extends past end of APK",
                        Severity::kError, offset,
                        "dataOffset=" + std::to_string(entry.dataOffset) +
                            " compressedSize=" +
                            std::to_string(entry.compressedSize));
  }

  if (mismatches.empty()) {
    entry.lfhMatchesCd = true;
  } else {
    issues.emplace_back(IssueCode::kLfhCdMismatch,
                        "LFH and Central Directory disagree for entry '" +
                            entry.name + "'",
                        Severity::kError, offset,
                        "mismatched fields: " + mismatches);
  }
}

}  // namespace

std::vector<size_t> findSignatureOccurrences(const uint8_t* data, size_t size,
                                             uint32_t signature) {
  return scanSignature(data, size, signature);
}

bool isCriticalZipEntryName(const std::string& name) {
  return name == "classes.dex" || name == "AndroidManifest.xml";
}

bool locateEocd(const uint8_t* data, size_t size, EocdRecord& out,
                IssueList& issues) {
  if (data == nullptr || size < kEocdFixedSize) {
    issues.emplace_back(IssueCode::kEocdNotFound,
                        "buffer is too small to contain an EOCD record",
                        Severity::kError, 0);
    return false;
  }

  constexpr uint32_t kMaxCommentLength = 65535;
  const size_t searchSpan = kEocdFixedSize + kMaxCommentLength;
  const size_t windowStart = size >= searchSpan ? size - searchSpan : 0;

  std::vector<size_t> candidates =
      scanSignature(data + windowStart, size - windowStart, kEocdSignature);
  for (size_t& candidate : candidates) candidate += windowStart;
  std::sort(candidates.begin(), candidates.end(), std::greater<size_t>());

  bool found = false;
  for (size_t offset : candidates) {
    if (offset + kEocdFixedSize > size) continue;

    const uint16_t commentLength = loadU16(data + offset + 20);
    const size_t commentEnd =
        offset + kEocdFixedSize + static_cast<size_t>(commentLength);

    // The authoritative EOCD must be the final structure: its comment length
    // must account for exactly the bytes remaining to EOF. This is the core
    // guard against EOCD signatures forged inside a trailing comment.
    if (commentEnd != size) continue;

    EocdRecord record;
    record.offset = offset;
    record.diskNumber = loadU16(data + offset + 4);
    record.cdStartDisk = loadU16(data + offset + 6);
    record.entriesOnDisk = loadU16(data + offset + 8);
    record.totalEntries = loadU16(data + offset + 10);
    record.cdSize = loadU32(data + offset + 12);
    record.cdOffset = loadU32(data + offset + 16);
    record.commentLength = commentLength;
    record.comment.assign(data + offset + kEocdFixedSize, data + commentEnd);

    if (record.cdOffset == kZip32Sentinel || record.cdSize == kZip32Sentinel ||
        record.totalEntries == 0xffffu) {
      issues.emplace_back(IssueCode::kZip64Unsupported,
                          "ZIP64 EOCD sentinel detected; this audit library "
                          "supports ZIP32 APK structures only",
                          Severity::kError, offset);
      return false;
    }

    const size_t cdOffset = static_cast<size_t>(record.cdOffset);
    const size_t cdSize = static_cast<size_t>(record.cdSize);
    const size_t cdEnd = cdOffset + cdSize;

    if (cdOffset > size || cdEnd > offset || cdEnd != offset) continue;
    if (!signatureAt(data, size, cdOffset, kCdSignature)) continue;

    out = std::move(record);
    found = true;
    break;
  }

  if (!found) {
    issues.emplace_back(IssueCode::kEocdNotFound,
                        "no EOCD record with an exact comment-length match and "
                        "a consistent Central Directory was found",
                        Severity::kError, size);
    return false;
  }

  // Explicitly intercept forged extra EOCD signatures embedded in the
  // authoritative EOCD comment.
  const std::vector<size_t> forged =
      scanSignature(out.comment.data(), out.comment.size(), kEocdSignature);
  for (size_t relative : forged) {
    const size_t absolute =
        out.offset + kEocdFixedSize + relative;
    issues.emplace_back(
        IssueCode::kEocdForgedSignatureInComment,
        "an extra EOCD signature appears inside the EOCD comment; this is a "
        "forged-EOCD smuggling attempt",
        Severity::kError, absolute,
        "comment-relative offset " + std::to_string(relative));
  }

  return true;
}

bool parseZipStructure(const uint8_t* data, size_t size, ZipStructure& zip,
                       IssueList& issues) {
  zip.fileSize = size;

  // Mandatory Janus guard, evaluated before any offset-dependent parsing:
  // byte 0 must be the first Local File Header. A prepended DEX/prefix shifts
  // every ZIP offset and may also defeat EOCD/CD consistency, so classify the
  // attack directly from the file prefix and the first LFH occurrence.
  if (size >= 4 && signatureAt(data, size, 0, kLfhSignature)) {
    zip.startsWithLocalFileHeader = true;
    zip.firstLocalHeaderOffset = 0;
  } else {
    zip.startsWithLocalFileHeader = false;
    const std::vector<size_t> lfhOccurrences =
        scanSignature(data, size, kLfhSignature);
    const size_t firstLfh =
        lfhOccurrences.empty() ? static_cast<size_t>(-1) : lfhOccurrences.front();
    zip.firstLocalHeaderOffset =
        (firstLfh == static_cast<size_t>(-1)) ? 0 : firstLfh;
    issues.emplace_back(
        IssueCode::kJanusPrefixBeforeFirstLfh,
        "file offset 0 is not a Local File Header signature; unknown bytes "
        "are concatenated before the first LFH (Janus prefix/DEX injection)",
        Severity::kError, 0,
        firstLfh == static_cast<size_t>(-1)
            ? "no LFH signature found anywhere in buffer"
            : "first LFH signature at offset " + std::to_string(firstLfh));
    // The offset-zero invariant is violated; every offset-based structure
    // (EOCD/CD/LFH) is untrustworthy for this buffer, so stop here.
    return false;
  }

  EocdRecord eocd;
  if (!locateEocd(data, size, eocd, issues)) return false;

  zip.eocd = eocd;
  zip.eocdLocated = true;
  zip.cdOffset = static_cast<size_t>(eocd.cdOffset);
  zip.cdEnd = zip.cdOffset + static_cast<size_t>(eocd.cdSize);

  if (zip.cdOffset > size || zip.cdEnd > size || zip.cdEnd < zip.cdOffset) {
    issues.emplace_back(IssueCode::kCdTruncated,
                        "declared Central Directory range is outside the APK",
                        Severity::kError, zip.cdOffset);
    return false;
  }

  ByteReader cdReader(data + zip.cdOffset, static_cast<size_t>(eocd.cdSize));
  std::unordered_map<std::string, size_t> nameToIndex;
  nameToIndex.reserve(static_cast<size_t>(eocd.totalEntries) * 2u + 1u);

  bool recordsParsed = true;
  for (uint16_t index = 0; index < eocd.totalEntries; ++index) {
    if (!cdReader.need(kCdFixedSize)) {
      issues.emplace_back(IssueCode::kCdTruncated,
                          "Central Directory record " +
                              std::to_string(index) + " is truncated",
                          Severity::kError,
                          zip.cdOffset + cdReader.tell());
      recordsParsed = false;
      break;
    }

    const size_t recordOffset = zip.cdOffset + cdReader.tell();
    uint32_t signature = 0;
    cdReader.readU32(signature);
    if (signature != kCdSignature) {
      issues.emplace_back(IssueCode::kCdSignatureInvalid,
                          "expected Central Directory signature at offset " +
                              std::to_string(recordOffset),
                          Severity::kError, recordOffset);
      recordsParsed = false;
      break;
    }

    ZipEntryInfo entry;
    cdReader.readU16(entry.versionMadeBy);
    cdReader.readU16(entry.versionNeeded);
    cdReader.readU16(entry.flags);
    cdReader.readU16(entry.compressionMethod);
    uint16_t modTime = 0;
    uint16_t modDate = 0;
    cdReader.readU16(modTime);
    cdReader.readU16(modDate);
    cdReader.readU32(entry.crc32);
    cdReader.readU32(entry.compressedSize);
    cdReader.readU32(entry.uncompressedSize);
    cdReader.readU16(entry.nameLength);
    cdReader.readU16(entry.extraLength);
    cdReader.readU16(entry.commentLength);
    cdReader.readU16(entry.diskStart);
    cdReader.readU16(entry.internalAttributes);
    cdReader.readU32(entry.externalAttributes);
    cdReader.readU32(entry.localHeaderOffset);

    const uint8_t* namePointer = nullptr;
    if (!cdReader.readBytes(entry.nameLength, namePointer)) {
      issues.emplace_back(IssueCode::kCdTruncated,
                          "truncated file name in CD record " +
                              std::to_string(index),
                          Severity::kError, recordOffset);
      recordsParsed = false;
      break;
    }
    entry.name.assign(reinterpret_cast<const char*>(namePointer),
                     static_cast<size_t>(entry.nameLength));
    if (!cdReader.readBytes(entry.extraLength, entry.extra) ||
        !cdReader.readBytes(entry.commentLength, entry.comment)) {
      issues.emplace_back(IssueCode::kCdTruncated,
                          "truncated extra/comment in CD record '" +
                              entry.name + "'",
                          Severity::kError, recordOffset);
      recordsParsed = false;
      break;
    }

    const auto insertResult =
        nameToIndex.emplace(entry.name, zip.entries.size());
    if (!insertResult.second) {
      const bool critical = isCriticalZipEntryName(entry.name);
      issues.emplace_back(
          critical ? IssueCode::kDuplicateCriticalZipEntry
                   : IssueCode::kDuplicateZipEntry,
          std::string(critical ? "duplicate Android-critical ZIP entry '"
                               : "duplicate ZIP entry name '") +
              entry.name + (critical ? "' (classes.dex/manifest smuggling)"
                                     : "'"),
          Severity::kError, recordOffset,
          "duplicate of CD entry index " +
              std::to_string(insertResult.first->second));
    }

    validateLocalHeader(data, size, entry, issues);

    if (entry.localHeaderOffset >= zip.cdOffset) {
      issues.emplace_back(IssueCode::kZipEntryBounds,
                          "entry '" + entry.name +
                              "' LFH offset points at/after Central Directory",
                          Severity::kError,
                          static_cast<uint64_t>(entry.localHeaderOffset));
    }

    zip.entries.push_back(std::move(entry));
  }

  if (recordsParsed) {
    zip.cdEnd = zip.cdOffset + cdReader.tell();
    if (cdReader.remaining() != 0 || !cdReader.ok()) {
      issues.emplace_back(IssueCode::kCdSizeMismatch,
                          "Central Directory declared size does not match the "
                          "bytes consumed by its records",
                          Severity::kError, zip.cdOffset,
                          "declared=" + std::to_string(eocd.cdSize) +
                              " consumed=" + std::to_string(cdReader.tell()));
    }
    if (zip.cdEnd != eocd.offset) {
      issues.emplace_back(IssueCode::kCdEocdGap,
                          "Central Directory does not end exactly at the EOCD "
                          "record start",
                          Severity::kError, zip.cdEnd,
                          "cdEnd=" + std::to_string(zip.cdEnd) +
                              " eocdOffset=" + std::to_string(eocd.offset));
    }
    if (!zip.entries.empty() && zip.entries.front().localHeaderOffset != 0) {
      issues.emplace_back(IssueCode::kLfhCdMismatch,
                          "the first Central Directory entry does not reference "
                          "an LFH at file offset 0",
                          Severity::kError,
                          static_cast<uint64_t>(
                              zip.entries.front().localHeaderOffset));
    }
  }

  return recordsParsed;
}

}  // namespace apkguard
