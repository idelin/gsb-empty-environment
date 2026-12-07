#include "mar_detector/mar_detector.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <sstream>

namespace mar_detector {

namespace {

std::uint32_t readBe32(const std::uint8_t* pointer) {
  return (static_cast<std::uint32_t>(pointer[0]) << 24) |
         (static_cast<std::uint32_t>(pointer[1]) << 16) |
         (static_cast<std::uint32_t>(pointer[2]) << 8) |
         static_cast<std::uint32_t>(pointer[3]);
}

std::uint64_t readBe64(const std::uint8_t* pointer) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value = (value << 8) | static_cast<std::uint64_t>(pointer[i]);
  }
  return value;
}

bool intervalsOverlap(std::uint64_t left_start, std::uint64_t left_end,
                      std::uint64_t right_start, std::uint64_t right_end) {
  return left_start < left_end && right_start < right_end &&
         std::max(left_start, right_start) < std::min(left_end, right_end);
}

std::string jsonEscape(const std::string& value) {
  std::string escaped;
  escaped.reserve(value.size() + 8);
  for (unsigned char character : value) {
    switch (character) {
      case '"':
        escaped += "\\\"";
        break;
      case '\\':
        escaped += "\\\\";
        break;
      case '\b':
        escaped += "\\b";
        break;
      case '\f':
        escaped += "\\f";
        break;
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        if (character < 0x20) {
          char buffer[7];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", character);
          escaped += buffer;
        } else {
          escaped.push_back(static_cast<char>(character));
        }
        break;
    }
  }
  return escaped;
}

std::string jsonString(const std::string& value) {
  return "\"" + jsonEscape(value) + "\"";
}

std::string displayPath(const std::string& path) {
  std::string result;
  result.reserve(path.size() + 4);
  for (char character : path) {
    if (character == '\0') {
      result += "\\0";
    } else {
      result.push_back(character);
    }
  }
  return result;
}

bool isAbsolutePath(const std::string& path) {
  if (path.empty()) {
    return false;
  }
  if (path[0] == '/' || path[0] == '\\') {
    return true;
  }
  return path.size() >= 3 &&
         std::isalpha(static_cast<unsigned char>(path[0])) != 0 &&
         path[1] == ':' && (path[2] == '/' || path[2] == '\\');
}

bool parseTlvEncoding(const std::vector<std::uint8_t>& payload,
                      unsigned tag_size, unsigned length_size,
                      std::vector<MarTlvRecord>& records) {
  records.clear();
  std::size_t position = 0;
  const std::size_t header_size = tag_size + length_size;

  while (position < payload.size()) {
    if (payload.size() - position < header_size) {
      return false;
    }

    std::uint64_t tag = 0;
    for (unsigned i = 0; i < tag_size; ++i) {
      tag = (tag << 8) | payload[position + i];
    }
    std::uint64_t length = 0;
    for (unsigned i = 0; i < length_size; ++i) {
      length = (length << 8) | payload[position + tag_size + i];
    }

    const std::size_t value_offset = position + header_size;
    if (length > static_cast<std::uint64_t>(payload.size() - value_offset)) {
      return false;
    }

    MarTlvRecord record;
    record.tag = static_cast<std::uint32_t>(tag);
    record.length = static_cast<std::uint32_t>(length);
    record.offset = 0;
    record.value.assign(payload.begin() + static_cast<std::ptrdiff_t>(value_offset),
                         payload.begin() +
                             static_cast<std::ptrdiff_t>(value_offset + length));
    records.push_back(std::move(record));
    position = value_offset + static_cast<std::size_t>(length);
  }

  return !records.empty();
}

void parseProductMetadata(MarAdditionalSection& section) {
  std::vector<MarTlvRecord> records;
  if (parseTlvEncoding(section.payload, 2, 2, records) ||
      parseTlvEncoding(section.payload, 4, 4, records) ||
      parseTlvEncoding(section.payload, 1, 1, records)) {
    section.tlvs = std::move(records);
    section.tlv_encoded = true;
    for (const MarTlvRecord& record : section.tlvs) {
      const std::string value(reinterpret_cast<const char*>(record.value.data()),
                              record.value.size());
      if (record.tag == 1) {
        section.channel = value;
      } else if (record.tag == 2) {
        section.product_version = value;
      }
    }
    return;
  }

  const std::vector<std::uint8_t>& payload = section.payload;
  const auto first_nul = std::find(payload.begin(), payload.end(), '\0');
  if (first_nul == payload.end()) {
    section.product_version.assign(reinterpret_cast<const char*>(payload.data()),
                                   payload.size());
    section.legacy_string_encoded = true;
    return;
  }

  const std::size_t channel_length =
      static_cast<std::size_t>(first_nul - payload.begin());
  section.channel.assign(reinterpret_cast<const char*>(payload.data()),
                         channel_length);

  const std::size_t version_start = channel_length + 1;
  if (version_start <= payload.size()) {
    const auto second_nul =
        std::find(payload.begin() + static_cast<std::ptrdiff_t>(version_start),
                  payload.end(), '\0');
    const std::size_t version_end =
        second_nul == payload.end()
            ? payload.size()
            : static_cast<std::size_t>(second_nul - payload.begin());
    section.product_version.assign(
        reinterpret_cast<const char*>(payload.data() + version_start),
        version_end - version_start);
  }

  section.legacy_string_encoded = true;
  section.tlvs.push_back(
      MarTlvRecord{1, static_cast<std::uint32_t>(channel_length),
                   std::vector<std::uint8_t>(payload.begin(), first_nul),
                   section.payload_offset});
  if (!section.product_version.empty()) {
    section.tlvs.push_back(MarTlvRecord{
        2, static_cast<std::uint32_t>(section.product_version.size()),
        std::vector<std::uint8_t>(section.product_version.data(),
                                  section.product_version.data() +
                                      section.product_version.size()),
        section.payload_offset + version_start});
  }
}

std::string pathFindingMessage(FindingCode code, const std::string& path) {
  std::string message = "Unsafe MAR entry path ";
  message += jsonEscape(displayPath(path));
  message += ": ";
  message += findingCodeName(code);
  return message;
}

class MarDetector {
 public:
  MarDetector(const std::vector<std::uint8_t>& bytes,
              const DetectionOptions& options)
      : bytes_(bytes), options_(options), input_size_(bytes.size()) {}

  DetectionReport run() {
    MarArchive& archive = report_.archive;
    archive.input_size = input_size_;

    if (input_size_ < 4 ||
        std::memcmp(bytes_.data(), kMarMagic, sizeof(kMarMagic)) != 0) {
      addFinding(FindingCode::InvalidMagic,
                 "MAR1 magic is missing or incorrect", 0,
                 std::min<std::uint64_t>(4, input_size_));
      return report_;
    }

    std::copy(kMarMagic, kMarMagic + 4, archive.magic.begin());

    if (input_size_ < kMarHeaderSize) {
      addFinding(FindingCode::HeaderTruncated,
                 "MAR fixed header requires 16 bytes", input_size_,
                 kMarHeaderSize - input_size_);
      return report_;
    }

    archive.header_parsed = true;
    archive.index_offset = readBe32(bytes_.data() + 4);
    archive.declared_file_size = readBe64(bytes_.data() + 8);

    if (archive.declared_file_size != input_size_) {
      addFinding(
          FindingCode::DeclaredSizeMismatch,
          "declared file_size does not match actual input length: declared=" +
              std::to_string(archive.declared_file_size) +
              ", actual=" + std::to_string(input_size_),
          8, 8);
    }

    parseSignatures();
    parseAdditionalSections();
    parseIndex();
    validateEntryPaths();
    checkRangesAndOverlaps();
    buildCanonicalStream();
    verifySignatures();

    report_.signature_verification_performed = options_.verify_signatures;
    return report_;
  }

 private:
  const std::vector<std::uint8_t>& bytes_;
  DetectionOptions options_;
  std::uint64_t input_size_;
  DetectionReport report_;

  void addFinding(FindingCode code, std::string message,
                  std::uint64_t offset = 0, std::uint64_t length = 0,
                  Severity severity = Severity::Critical,
                  const std::string& path = {},
                  const std::string& related_path = {},
                  std::uint64_t related_offset = 0,
                  std::uint64_t related_length = 0) {
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.message = std::move(message);
    finding.offset = offset;
    finding.length = length;
    finding.path = path;
    finding.related_path = related_path;
    finding.related_offset = related_offset;
    finding.related_length = related_length;
    report_.findings.push_back(std::move(finding));
  }

  bool readU32At(std::uint64_t offset, std::uint32_t& value) const {
    if (offset > input_size_ || input_size_ - offset < 4) {
      return false;
    }
    value = readBe32(bytes_.data() + static_cast<std::size_t>(offset));
    return true;
  }

  void authorizeSignature(MarSignature& signature) {
    signature.authorized =
        options_.allowed_algorithm_ids.count(signature.algorithm_id) != 0;
    if (signature.authorized) {
      return;
    }

    std::string allowed;
    for (std::uint32_t algorithm : options_.allowed_algorithm_ids) {
      if (!allowed.empty()) {
        allowed += ", ";
      }
      allowed += std::to_string(algorithm);
    }
    addFinding(
        FindingCode::SignatureAlgorithmUnauthorized,
        "signature algorithm ID " + std::to_string(signature.algorithm_id) +
            " is not in the authorized allow-list [" + allowed + "]",
        signature.algorithm_offset, 4);
  }

  void parseSignatures() {
    MarArchive& archive = report_.archive;
    std::uint64_t position = kMarHeaderSize;
    std::uint32_t signature_count = 0;

    if (!readU32At(position, signature_count)) {
      addFinding(FindingCode::SignatureCountTruncated,
                 "signature count field is truncated", position,
                 input_size_ - position);
      archive.signature_block_end = position;
      return;
    }

    archive.signature_count = signature_count;
    position += 4;

    if (signature_count == 0) {
      addFinding(FindingCode::SignatureCountZero,
                 "MAR archive contains zero signatures", kMarHeaderSize, 4);
    }

    for (std::uint32_t index = 0; index < signature_count; ++index) {
      MarSignature signature;
      signature.entry_offset = position;

      std::uint64_t header_end = 0;
      if (!checkedAddU64(position, 8, &header_end) || header_end > input_size_) {
        addFinding(FindingCode::SignatureEntryTruncated,
                   "signature entry header is truncated", position,
                   input_size_ - position);
        archive.signature_block_end = position;
        return;
      }

      signature.algorithm_offset = position;
      signature.algorithm_id =
          readBe32(bytes_.data() + static_cast<std::size_t>(position));
      signature.length_offset = position + 4;
      signature.length =
          readBe32(bytes_.data() + static_cast<std::size_t>(position + 4));
      signature.payload_offset = position + 8;

      std::uint64_t payload_end = 0;
      if (!checkedAddU64(signature.payload_offset, signature.length,
                         &payload_end) ||
          payload_end > input_size_) {
        signature.end_offset =
            checkedAddU64(signature.payload_offset, signature.length,
                          &payload_end)
                ? payload_end
                : std::numeric_limits<std::uint64_t>::max();
        archive.signatures.push_back(signature);
        authorizeSignature(archive.signatures.back());
        addFinding(FindingCode::SignaturePayloadOutOfBounds,
                   "signature payload interval is truncated or overflows",
                   signature.payload_offset, signature.length);
        archive.signature_block_end = position + 8;
        return;
      }

      signature.end_offset = payload_end;
      signature.signature.assign(
          bytes_.begin() + static_cast<std::ptrdiff_t>(signature.payload_offset),
          bytes_.begin() + static_cast<std::ptrdiff_t>(payload_end));
      archive.signatures.push_back(std::move(signature));
      authorizeSignature(archive.signatures.back());
      position = payload_end;
    }

    archive.signature_block_end = position;
    archive.signature_block_parsed = true;
  }

  void parseAdditionalSections() {
    MarArchive& archive = report_.archive;
    if (!archive.signature_block_parsed) {
      archive.additional_block_start = archive.signature_block_end;
      archive.additional_block_end = archive.signature_block_end;
      return;
    }

    std::uint64_t position = archive.signature_block_end;
    archive.additional_block_start = position;

    std::uint32_t section_count = 0;
    if (!readU32At(position, section_count)) {
      addFinding(FindingCode::AdditionalCountTruncated,
                 "additional section count field is truncated", position,
                 input_size_ - position);
      archive.additional_block_end = position;
      return;
    }

    archive.additional_section_count = section_count;
    position += 4;

    for (std::uint32_t index = 0; index < section_count; ++index) {
      MarAdditionalSection section;
      section.offset = position;

      std::uint64_t header_end = 0;
      if (!checkedAddU64(position, 8, &header_end) || header_end > input_size_) {
        addFinding(FindingCode::AdditionalHeaderTruncated,
                   "additional section header is truncated", position,
                   input_size_ - position);
        archive.additional_block_end = position;
        return;
      }

      section.length = readBe32(bytes_.data() + static_cast<std::size_t>(position));
      section.type =
          readBe32(bytes_.data() + static_cast<std::size_t>(position + 4));
      section.payload_offset = position + 8;

      if (section.length < 8) {
        section.end = position + section.length;
        archive.additional_sections.push_back(section);
        addFinding(
            FindingCode::AdditionalSectionLengthUnderflow,
            "additional section BlockSize=" + std::to_string(section.length) +
                " is smaller than its 8-byte header; payload length subtraction "
                "would underflow and shift subsequent parsing",
            position, 4);
        archive.additional_block_end = position + 8;
        return;
      }

      std::uint64_t section_end = 0;
      if (!checkedAddU64(position, section.length, &section_end) ||
          section_end > input_size_) {
        section.end = section_end;
        archive.additional_sections.push_back(section);
        addFinding(FindingCode::AdditionalSectionTruncated,
                   "additional section extends beyond the input or overflows",
                   position, section.length);
        archive.additional_block_end = std::min(section_end, input_size_);
        return;
      }

      section.end = section_end;
      section.payload.assign(
          bytes_.begin() + static_cast<std::ptrdiff_t>(section.payload_offset),
          bytes_.begin() + static_cast<std::ptrdiff_t>(section_end));
      parseProductMetadata(section);
      if (section.type == kProductInfoBlockId && section.product_version.empty() &&
          !section.payload.empty()) {
        addFinding(FindingCode::ProductTlvMalformed,
                   "product information section does not contain a recognizable "
                   "TLV or NUL-terminated product version",
                   section.payload_offset, section.payload.size(),
                   Severity::Warning);
      }

      archive.additional_sections.push_back(std::move(section));
      position = section_end;
    }

    archive.additional_block_end = position;
    archive.additional_block_parsed = true;
  }

  bool detectEmbeddedNulTail(std::size_t tail_position, std::size_t tail_length,
                              const MarEntry& previous_entry) {
    if (tail_length == 0) {
      return false;
    }

    const std::uint8_t* tail = bytes_.data() + tail_position;
    const std::uint8_t* nul =
        static_cast<const std::uint8_t*>(std::memchr(tail, '\0', tail_length));
    if (nul == nullptr || nul == tail) {
      return false;
    }

    const std::size_t suffix_length =
        static_cast<std::size_t>(nul - tail);
    const std::string suffix(reinterpret_cast<const char*>(tail), suffix_length);
    const bool looks_like_path =
        suffix.find('/') != std::string::npos ||
        suffix.find('\\') != std::string::npos ||
        suffix.find("..") != std::string::npos;
    if (!looks_like_path) {
      return false;
    }

    addFinding(FindingCode::PathEmbeddedNul,
               "MAR path contains an embedded NUL used for truncation smuggling; "
               "smuggled suffix: " + displayPath(suffix),
               previous_entry.path_terminator_offset, 1, Severity::Critical,
               previous_entry.path);
    report_.findings.back().details["smuggled_suffix"] = suffix;

    std::string normalized_suffix;
    FindingCode suffix_code = FindingCode::Unknown;
    if (!validateMarPath(suffix, &normalized_suffix, &suffix_code)) {
      addFinding(suffix_code, pathFindingMessage(suffix_code, suffix),
                 tail_position, suffix_length, Severity::Critical, suffix);
    }
    return true;
  }

  void parseIndex() {
    MarArchive& archive = report_.archive;
    archive.index_header_offset = archive.index_offset;

    if (archive.index_offset > input_size_ ||
        input_size_ - archive.index_offset < 4) {
      addFinding(FindingCode::IndexOffsetOutOfBounds,
                 "index_offset " + std::to_string(archive.index_offset) +
                     " does not point to a readable index length field",
                 archive.index_offset, 4);
      return;
    }

    archive.index_length =
        readBe32(bytes_.data() + static_cast<std::size_t>(archive.index_offset));
    archive.index_body_offset = archive.index_offset + 4;

    std::uint64_t declared_end = 0;
    if (!checkedAddU64(archive.index_body_offset, archive.index_length,
                       &declared_end)) {
      addFinding(FindingCode::IndexRangeOverflow,
                 "index block offset plus index length overflows uint64",
                 archive.index_offset, 4);
      archive.index_block_end =
          std::numeric_limits<std::uint64_t>::max();
      return;
    }
    archive.index_block_end = declared_end;

    if (declared_end > input_size_) {
      addFinding(FindingCode::IndexLengthTruncated,
                 "index block extends beyond the input: declared_end=" +
                     std::to_string(declared_end) +
                     ", actual_size=" + std::to_string(input_size_),
                 archive.index_offset, declared_end - archive.index_offset);
    }

    const std::uint64_t available_end = std::min(declared_end, input_size_);
    std::size_t position =
        static_cast<std::size_t>(archive.index_body_offset);

    while (static_cast<std::uint64_t>(position) < available_end) {
      MarEntry entry;
      entry.entry_offset = position;

      if (available_end - static_cast<std::uint64_t>(position) < 12) {
        const std::size_t remaining =
            static_cast<std::size_t>(available_end - position);
        if (!archive.entries.empty() &&
            detectEmbeddedNulTail(position, remaining, archive.entries.back())) {
          break;
        }
        addFinding(FindingCode::ItemHeaderTruncated,
                    "MARItem fixed header is truncated", position, remaining);
        break;
      }

      entry.offset_field_offset = position;
      entry.offset = readBe32(bytes_.data() + position);
      entry.length_field_offset = position + 4;
      entry.length = readBe32(bytes_.data() + position + 4);
      entry.flags_field_offset = position + 8;
      entry.flags = readBe32(bytes_.data() + position + 8);
      entry.path_offset = position + 12;

      const std::size_t path_remaining =
          static_cast<std::size_t>(available_end - entry.path_offset);
      const std::uint8_t* path_start = bytes_.data() + entry.path_offset;
      const std::uint8_t* nul =
          static_cast<const std::uint8_t*>(std::memchr(path_start, '\0',
                                                       path_remaining));
      if (nul == nullptr) {
        addFinding(FindingCode::ItemPathNotTerminated,
                    "MARItem path is not NUL-terminated inside the index block",
                    entry.path_offset, path_remaining);
        entry.path.assign(reinterpret_cast<const char*>(path_start),
                          path_remaining);
        entry.path_valid = false;
        archive.entries.push_back(std::move(entry));
        break;
      }

      const std::size_t nul_position =
          static_cast<std::size_t>(nul - bytes_.data());
      entry.path_terminator_offset = nul_position;
      entry.path.assign(reinterpret_cast<const char*>(path_start),
                        nul_position - entry.path_offset);
      entry.path_valid = true;
      archive.entries.push_back(std::move(entry));
      position = nul_position + 1;
    }

    archive.index_parsed = true;

    if (declared_end < input_size_) {
      addFinding(FindingCode::IndexBlockTrailingBytes,
                 "bytes remain after the declared tail index block",
                 declared_end, input_size_ - declared_end,
                 Severity::Critical);
    }
  }

  void validateEntryPaths() {
    MarArchive& archive = report_.archive;
    std::map<std::string, std::size_t> normalized_owners;

    for (std::size_t index = 0; index < archive.entries.size(); ++index) {
      MarEntry& entry = archive.entries[index];
      std::string normalized;
      FindingCode code = FindingCode::Unknown;
      const bool valid = validateMarPath(entry.path, &normalized, &code);
      entry.path_valid = valid;
      entry.normalized_path = normalized;

      if (!valid) {
        addFinding(code, pathFindingMessage(code, entry.path),
                   entry.path_offset, entry.path.size() + 1);
        continue;
      }

      std::string collision_key = normalized;
      if (options_.detect_case_insensitive_path_collisions) {
        for (char& character : collision_key) {
          character = static_cast<char>(
              std::tolower(static_cast<unsigned char>(character)));
        }
      }

      const auto existing = normalized_owners.find(collision_key);
      if (existing == normalized_owners.end()) {
        normalized_owners.emplace(collision_key, index);
        continue;
      }

      const MarEntry& owner = archive.entries[existing->second];
      addFinding(FindingCode::DuplicateNormalizedPath,
                 "entry paths normalize to the same target: \"" +
                     displayPath(owner.path) + "\" and \"" +
                     displayPath(entry.path) + "\" both normalize to \"" +
                     normalized + "\"",
                 entry.path_offset, entry.path.size() + 1, Severity::Critical,
                 entry.path, owner.path, owner.entry_offset,
                 owner.path.size() + 1);
    }
  }

  struct StructuralRange {
    std::string label;
    FindingCode code;
    std::uint64_t start;
    std::uint64_t end;
  };

  void checkRangesAndOverlaps() {
    MarArchive& archive = report_.archive;
    std::vector<StructuralRange> structural_ranges;
    structural_ranges.push_back(
        {"fixed header", FindingCode::DataRangeOverlapsHeader, 0,
         kMarHeaderSize});

    if (input_size_ >= 20) {
      structural_ranges.push_back(
          {"signature count", FindingCode::DataRangeOverlapsSignatureBlock, 16,
           20});
    }
    for (const MarSignature& signature : archive.signatures) {
      structural_ranges.push_back(
          {"signature entry", FindingCode::DataRangeOverlapsSignatureBlock,
           signature.entry_offset, signature.end_offset});
    }

    if (archive.additional_block_start + 4 <= input_size_) {
      structural_ranges.push_back(
          {"additional section count",
           FindingCode::DataRangeOverlapsAdditionalSections,
           archive.additional_block_start, archive.additional_block_start + 4});
    }
    for (const MarAdditionalSection& section : archive.additional_sections) {
      structural_ranges.push_back(
          {"additional section",
           FindingCode::DataRangeOverlapsAdditionalSections, section.offset,
           section.end});
    }

    if (archive.index_parsed) {
      structural_ranges.push_back(
          {"index block", FindingCode::DataRangeOverlapsIndexBlock,
           archive.index_header_offset, archive.index_block_end});
    }

    std::vector<bool> range_valid(archive.entries.size(), false);
    std::vector<std::uint64_t> range_end(archive.entries.size(), 0);

    for (std::size_t index = 0; index < archive.entries.size(); ++index) {
      const MarEntry& entry = archive.entries[index];
      std::uint64_t end = 0;
      if (!checkedAddU64(entry.offset, entry.length, &end)) {
        addFinding(FindingCode::ItemRangeOverflow,
                   "MARItem offset + length overflows uint64",
                   entry.entry_offset, 12, Severity::Critical, entry.path);
        continue;
      }

      range_valid[index] = true;
      range_end[index] = end;

      if (end > input_size_) {
        addFinding(FindingCode::ItemRangeOutOfBounds,
                   "MARItem data interval [" + std::to_string(entry.offset) +
                       ", " + std::to_string(end) + ") is outside input size " +
                       std::to_string(input_size_),
                   entry.offset, entry.length, Severity::Critical, entry.path);
      }
    }

    for (std::size_t index = 0; index < archive.entries.size(); ++index) {
      if (!range_valid[index]) {
        continue;
      }
      const MarEntry& entry = archive.entries[index];
      const std::uint64_t end = range_end[index];

      for (const StructuralRange& range : structural_ranges) {
        if (!intervalsOverlap(entry.offset, end, range.start, range.end)) {
          continue;
        }
        const std::uint64_t overlap_start = std::max(entry.offset, range.start);
        const std::uint64_t overlap_end = std::min(end, range.end);
        addFinding(
            range.code,
            "MARItem \"" + displayPath(entry.path) +
                "\" data interval overlaps " + range.label +
                " interval [" + std::to_string(range.start) + ", " +
                std::to_string(range.end) + ")",
            overlap_start, overlap_end - overlap_start, Severity::Critical,
            entry.path, range.label, range.start, range.end - range.start);
      }
    }

    for (std::size_t left = 0; left < archive.entries.size(); ++left) {
      if (!range_valid[left]) {
        continue;
      }
      for (std::size_t right = left + 1; right < archive.entries.size(); ++right) {
        if (!range_valid[right]) {
          continue;
        }
        const MarEntry& first = archive.entries[left];
        const MarEntry& second = archive.entries[right];
        if (!intervalsOverlap(first.offset, range_end[left], second.offset,
                              range_end[right])) {
          continue;
        }

        const std::uint64_t overlap_start =
            std::max(first.offset, second.offset);
        const std::uint64_t overlap_end =
            std::min(range_end[left], range_end[right]);
        addFinding(
            FindingCode::DataRangeOverlap,
            "MARItem data intervals overlap: \"" + displayPath(first.path) +
                "\" [" + std::to_string(first.offset) + ", " +
                std::to_string(range_end[left]) + ") and \"" +
                displayPath(second.path) + "\" [" + std::to_string(second.offset) +
                ", " + std::to_string(range_end[right]) + ")",
            overlap_start, overlap_end - overlap_start, Severity::Critical,
            first.path, second.path, second.offset, second.length);
      }
    }
  }

  void buildCanonicalStream() {
    MarArchive& archive = report_.archive;
    if (!archive.header_parsed) {
      return;
    }

    std::vector<std::uint8_t> stream;
    auto append_range = [&](std::uint64_t offset,
                            std::uint64_t length) -> bool {
      if (length == 0) {
        return true;
      }
      if (offset > input_size_ || length > input_size_ - offset) {
        return false;
      }
      stream.insert(stream.end(),
                    bytes_.begin() + static_cast<std::ptrdiff_t>(offset),
                    bytes_.begin() +
                        static_cast<std::ptrdiff_t>(offset + length));
      return true;
    };

    if (!append_range(0, kMarHeaderSize)) {
      return;
    }
    if (input_size_ >= 20 && !append_range(kMarHeaderSize, 4)) {
      return;
    }

    for (const MarSignature& signature : archive.signatures) {
      if (signature.payload_offset < signature.entry_offset ||
          !append_range(signature.entry_offset,
                        signature.payload_offset - signature.entry_offset)) {
        return;
      }
    }

    if (!archive.additional_block_parsed) {
      return;
    }
    if (!append_range(archive.additional_block_start,
                      archive.additional_block_end -
                          archive.additional_block_start)) {
      return;
    }

    if (archive.index_header_offset < archive.additional_block_end ||
        !append_range(archive.additional_block_end,
                      archive.index_header_offset -
                          archive.additional_block_end)) {
      return;
    }

    if (!archive.index_parsed || archive.index_block_end > input_size_) {
      return;
    }
    if (!append_range(archive.index_header_offset,
                      archive.index_block_end - archive.index_header_offset)) {
      return;
    }

    archive.canonical_signed_stream = std::move(stream);
    archive.canonical_stream_built = true;
  }

  void verifySignatures() {
    MarArchive& archive = report_.archive;
    report_.signature_verification_performed = options_.verify_signatures;

    if (!options_.verify_signatures) {
      return;
    }
    if (!options_.signature_verifier) {
      if (options_.require_signature_verifier) {
        addFinding(FindingCode::SignatureVerifierMissing,
                   "no cryptographic signature verification callback was "
                   "injected");
      }
      return;
    }
    if (archive.signatures.empty()) {
      return;
    }
    if (!archive.canonical_stream_built) {
      addFinding(FindingCode::SignatureVerificationFailed,
                 "canonical signed stream could not be reconstructed from the "
                 "parsed archive layout");
      return;
    }

    for (MarSignature& signature : archive.signatures) {
      if (!signature.authorized) {
        continue;
      }

      bool accepted = false;
      try {
        accepted = options_.signature_verifier(
            signature, archive.canonical_signed_stream);
      } catch (const std::exception& exception) {
        signature.verifier_error = exception.what();
        addFinding(FindingCode::SignatureVerifierError,
                   std::string("signature verifier threw: ") + exception.what(),
                   signature.payload_offset, signature.length);
        continue;
      } catch (...) {
        signature.verifier_error = "unknown exception";
        addFinding(FindingCode::SignatureVerifierError,
                   "signature verifier threw an unknown exception",
                   signature.payload_offset, signature.length);
        continue;
      }

      signature.verified = accepted;
      if (accepted) {
        ++report_.verified_signature_count;
      } else {
        addFinding(FindingCode::SignatureVerificationFailed,
                   "injected signature verifier rejected algorithm ID " +
                       std::to_string(signature.algorithm_id),
                   signature.payload_offset, signature.length);
      }
    }
  }
};

}  // namespace

const char* severityName(Severity severity) {
  switch (severity) {
    case Severity::Info:
      return "info";
    case Severity::Warning:
      return "warning";
    case Severity::Critical:
      return "critical";
  }
  return "unknown";
}

const char* findingCodeName(FindingCode code) {
  switch (code) {
    case FindingCode::Unknown:
      return "UNKNOWN";
    case FindingCode::InvalidMagic:
      return "INVALID_MAGIC";
    case FindingCode::HeaderTruncated:
      return "HEADER_TRUNCATED";
    case FindingCode::DeclaredSizeMismatch:
      return "DECLARED_SIZE_MISMATCH";
    case FindingCode::IndexOffsetOutOfBounds:
      return "INDEX_OFFSET_OUT_OF_BOUNDS";
    case FindingCode::IndexHeaderTruncated:
      return "INDEX_HEADER_TRUNCATED";
    case FindingCode::IndexLengthTruncated:
      return "INDEX_LENGTH_TRUNCATED";
    case FindingCode::IndexRangeOverflow:
      return "INDEX_RANGE_OVERFLOW";
    case FindingCode::IndexBlockTrailingBytes:
      return "INDEX_BLOCK_TRAILING_BYTES";
    case FindingCode::SignatureCountTruncated:
      return "SIGNATURE_COUNT_TRUNCATED";
    case FindingCode::SignatureCountZero:
      return "SIGNATURE_COUNT_ZERO";
    case FindingCode::SignatureEntryTruncated:
      return "SIGNATURE_ENTRY_TRUNCATED";
    case FindingCode::SignatureLengthInvalid:
      return "SIGNATURE_LENGTH_INVALID";
    case FindingCode::SignaturePayloadOutOfBounds:
      return "SIGNATURE_PAYLOAD_OUT_OF_BOUNDS";
    case FindingCode::SignatureAlgorithmUnauthorized:
      return "SIGNATURE_ALGORITHM_UNAUTHORIZED";
    case FindingCode::SignatureVerifierMissing:
      return "SIGNATURE_VERIFIER_MISSING";
    case FindingCode::SignatureVerificationFailed:
      return "SIGNATURE_VERIFICATION_FAILED";
    case FindingCode::SignatureVerifierError:
      return "SIGNATURE_VERIFIER_ERROR";
    case FindingCode::AdditionalCountTruncated:
      return "ADDITIONAL_COUNT_TRUNCATED";
    case FindingCode::AdditionalHeaderTruncated:
      return "ADDITIONAL_HEADER_TRUNCATED";
    case FindingCode::AdditionalSectionLengthUnderflow:
      return "ADDITIONAL_SECTION_LENGTH_UNDERFLOW";
    case FindingCode::AdditionalSectionTruncated:
      return "ADDITIONAL_SECTION_TRUNCATED";
    case FindingCode::ProductTlvMalformed:
      return "PRODUCT_TLV_MALFORMED";
    case FindingCode::ItemHeaderTruncated:
      return "ITEM_HEADER_TRUNCATED";
    case FindingCode::ItemPathNotTerminated:
      return "ITEM_PATH_NOT_TERMINATED";
    case FindingCode::ItemRangeOverflow:
      return "ITEM_RANGE_OVERFLOW";
    case FindingCode::ItemRangeOutOfBounds:
      return "ITEM_RANGE_OUT_OF_BOUNDS";
    case FindingCode::DataRangeOverlap:
      return "DATA_RANGE_OVERLAP";
    case FindingCode::DataRangeOverlapsHeader:
      return "DATA_RANGE_OVERLAPS_HEADER";
    case FindingCode::DataRangeOverlapsSignatureBlock:
      return "DATA_RANGE_OVERLAPS_SIGNATURE_BLOCK";
    case FindingCode::DataRangeOverlapsAdditionalSections:
      return "DATA_RANGE_OVERLAPS_ADDITIONAL_SECTIONS";
    case FindingCode::DataRangeOverlapsIndexBlock:
      return "DATA_RANGE_OVERLAPS_INDEX_BLOCK";
    case FindingCode::PathEmpty:
      return "PATH_EMPTY";
    case FindingCode::PathAbsolute:
      return "PATH_ABSOLUTE";
    case FindingCode::PathTraversal:
      return "PATH_TRAVERSAL";
    case FindingCode::PathEmbeddedNul:
      return "PATH_EMBEDDED_NUL";
    case FindingCode::DuplicateNormalizedPath:
      return "DUPLICATE_NORMALIZED_PATH";
  }
  return "UNKNOWN";
}

bool checkedAddU64(std::uint64_t left, std::uint64_t right,
                   std::uint64_t* result) {
  if (right > std::numeric_limits<std::uint64_t>::max() - left) {
    return false;
  }
  if (result != nullptr) {
    *result = left + right;
  }
  return true;
}

bool validateMarPath(const std::string& path, std::string* normalized_path,
                     FindingCode* code) {
  auto fail = [&](FindingCode failure_code) -> bool {
    if (code != nullptr) {
      *code = failure_code;
    }
    return false;
  };

  if (path.empty()) {
    return fail(FindingCode::PathEmpty);
  }
  if (path.find('\0') != std::string::npos) {
    return fail(FindingCode::PathEmbeddedNul);
  }
  if (isAbsolutePath(path)) {
    return fail(FindingCode::PathAbsolute);
  }

  std::vector<std::string> components;
  std::string component;
  for (char character : path) {
    if (character == '/' || character == '\\') {
      if (!component.empty()) {
        components.push_back(component);
        component.clear();
      }
    } else {
      component.push_back(character);
    }
  }
  if (!component.empty()) {
    components.push_back(component);
  }

  std::vector<std::string> normalized_components;
  for (const std::string& part : components) {
    if (part == "..") {
      return fail(FindingCode::PathTraversal);
    }
    if (part == ".") {
      continue;
    }
    normalized_components.push_back(part);
  }

  if (normalized_components.empty()) {
    return fail(FindingCode::PathEmpty);
  }

  std::string normalized;
  for (std::size_t index = 0; index < normalized_components.size(); ++index) {
    if (index != 0) {
      normalized.push_back('/');
    }
    normalized += normalized_components[index];
  }

  if (normalized_path != nullptr) {
    *normalized_path = normalized;
  }
  if (code != nullptr) {
    *code = FindingCode::Unknown;
  }
  return true;
}

DetectionReport detectMar(const std::vector<std::uint8_t>& bytes,
                          const DetectionOptions& options) {
  MarDetector detector(bytes, options);
  return detector.run();
}

DetectionReport detectMar(const std::uint8_t* bytes, std::size_t size,
                          const DetectionOptions& options) {
  if (bytes == nullptr && size != 0) {
    DetectionReport report;
    Finding finding;
    finding.severity = Severity::Critical;
    finding.code = FindingCode::HeaderTruncated;
    finding.message = "null input pointer with non-zero size";
    report.findings.push_back(std::move(finding));
    return report;
  }
  const std::vector<std::uint8_t> copy(bytes, bytes + size);
  return detectMar(copy, options);
}

bool buildCanonicalSignedStream(const std::vector<std::uint8_t>& mar,
                                std::vector<std::uint8_t>& canonical_stream,
                                std::string* error) {
  DetectionOptions options;
  options.verify_signatures = false;
  const DetectionReport report = detectMar(mar, options);
  if (!report.archive.canonical_stream_built) {
    if (error != nullptr) {
      *error = "canonical signed stream could not be reconstructed";
    }
    return false;
  }
  canonical_stream = report.archive.canonical_signed_stream;
  return true;
}

bool DetectionReport::hasCriticalFinding() const {
  return std::any_of(findings.begin(), findings.end(),
                     [](const Finding& finding) {
                       return finding.severity == Severity::Critical;
                     });
}

bool DetectionReport::hasCode(FindingCode code) const {
  return findCode(code) != nullptr;
}

const Finding* DetectionReport::findCode(FindingCode code) const {
  const auto iterator =
      std::find_if(findings.begin(), findings.end(),
                   [code](const Finding& finding) { return finding.code == code; });
  return iterator == findings.end() ? nullptr : &*iterator;
}

std::string reportToJson(const DetectionReport& report) {
  std::ostringstream output;
  output << '{';
  output << "\"safe\":" << (report.isClean() ? "true" : "false") << ',';
  output << "\"critical\":" << (report.hasCriticalFinding() ? "true" : "false")
         << ',';
  output << "\"signature_verification_performed\":"
         << (report.signature_verification_performed ? "true" : "false") << ',';
  output << "\"verified_signature_count\":"
         << report.verified_signature_count << ',';

  output << "\"findings\":[";
  for (std::size_t index = 0; index < report.findings.size(); ++index) {
    const Finding& finding = report.findings[index];
    if (index != 0) {
      output << ',';
    }
    output << '{';
    output << "\"severity\":" << jsonString(severityName(finding.severity))
           << ',';
    output << "\"code\":" << jsonString(findingCodeName(finding.code)) << ',';
    output << "\"message\":" << jsonString(finding.message) << ',';
    output << "\"offset\":" << finding.offset << ',';
    output << "\"length\":" << finding.length << ',';
    output << "\"path\":" << jsonString(finding.path) << ',';
    output << "\"related_path\":" << jsonString(finding.related_path) << ',';
    output << "\"related_offset\":" << finding.related_offset << ',';
    output << "\"related_length\":" << finding.related_length;
    if (!finding.details.empty()) {
      output << ",\"details\":{";
      bool first_detail = true;
      for (const auto& [key, value] : finding.details) {
        if (!first_detail) {
          output << ',';
        }
        first_detail = false;
        output << jsonString(key) << ':' << jsonString(value);
      }
      output << '}';
    }
    output << '}';
  }
  output << "],";

  const MarArchive& archive = report.archive;
  output << "\"archive\":{";
  output << "\"input_size\":" << archive.input_size << ',';
  output << "\"index_offset\":" << archive.index_offset << ',';
  output << "\"declared_file_size\":" << archive.declared_file_size << ',';
  output << "\"signature_count\":" << archive.signature_count << ',';
  output << "\"additional_section_count\":" << archive.additional_section_count
         << ',';
  output << "\"index_length\":" << archive.index_length << ',';
  output << "\"canonical_stream_size\":" << archive.canonical_signed_stream.size()
         << ',';

  output << "\"signatures\":[";
  for (std::size_t index = 0; index < archive.signatures.size(); ++index) {
    const MarSignature& signature = archive.signatures[index];
    if (index != 0) {
      output << ',';
    }
    output << '{' << "\"algorithm_id\":" << signature.algorithm_id << ',';
    output << "\"length\":" << signature.length << ',';
    output << "\"entry_offset\":" << signature.entry_offset << ',';
    output << "\"payload_offset\":" << signature.payload_offset << ',';
    output << "\"authorized\":" << (signature.authorized ? "true" : "false")
           << ',';
    output << "\"verified\":" << (signature.verified ? "true" : "false") << '}';
  }
  output << "],";

  output << "\"additional_sections\":[";
  for (std::size_t index = 0; index < archive.additional_sections.size();
       ++index) {
    const MarAdditionalSection& section = archive.additional_sections[index];
    if (index != 0) {
      output << ',';
    }
    output << '{' << "\"length\":" << section.length << ',';
    output << "\"type\":" << section.type << ',';
    output << "\"offset\":" << section.offset << ',';
    output << "\"channel\":" << jsonString(section.channel) << ',';
    output << "\"product_version\":" << jsonString(section.product_version)
           << '}';
  }
  output << "],";

  output << "\"entries\":[";
  for (std::size_t index = 0; index < archive.entries.size(); ++index) {
    const MarEntry& entry = archive.entries[index];
    if (index != 0) {
      output << ',';
    }
    output << '{' << "\"offset\":" << entry.offset << ',';
    output << "\"length\":" << entry.length << ',';
    output << "\"flags\":" << entry.flags << ',';
    output << "\"path\":" << jsonString(entry.path) << ',';
    output << "\"normalized_path\":" << jsonString(entry.normalized_path) << ',';
    output << "\"path_valid\":" << (entry.path_valid ? "true" : "false") << '}';
  }
  output << "]}}";
  return output.str();
}

std::string DetectionReport::toJson() const {
  return reportToJson(*this);
}

}  // namespace mar_detector
