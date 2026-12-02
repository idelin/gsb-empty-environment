#include "firmware_verifier/firmware_verifier.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fwverify {

namespace {

constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);

bool isCodeType(std::uint32_t type_flags) {
  return (type_flags & FPT_TYPE_MASK) == FPT_PARTITION_CODE;
}

void addIssue(std::vector<Issue>& issues, IssueCode code,
              const std::string& message, std::size_t offset = 0) {
  issues.push_back(Issue{code, message, offset});
}

bool magicAt(ImageView image, std::size_t offset,
             const std::array<char, 4>& magic) {
  if (offset > image.size || image.size - offset < magic.size()) {
    return false;
  }
  return std::memcmp(image.data + offset, magic.data(), magic.size()) == 0;
}

bool readU32Le(ImageView image, std::size_t offset, std::uint32_t& value) {
  if (offset > image.size || image.size - offset < sizeof(std::uint32_t)) {
    return false;
  }
  const std::uint8_t* pointer = image.data + offset;
  value = static_cast<std::uint32_t>(pointer[0]) |
          (static_cast<std::uint32_t>(pointer[1]) << 8) |
          (static_cast<std::uint32_t>(pointer[2]) << 16) |
          (static_cast<std::uint32_t>(pointer[3]) << 24);
  return true;
}

std::string decodeFixedName(const char* pointer, std::size_t length) {
  std::string name(pointer, length);
  const std::size_t nul = name.find('\0');
  if (nul != std::string::npos) {
    name.resize(nul);
  }
  return name;
}

std::string toHex(const Sha256Digest& digest) {
  static const char digits[] = "0123456789abcdef";
  std::string result;
  result.resize(digest.size() * 2);
  for (std::size_t i = 0; i < digest.size(); ++i) {
    result[i * 2] = digits[digest[i] >> 4];
    result[i * 2 + 1] = digits[digest[i] & 0x0F];
  }
  return result;
}

std::size_t findFptOffset(ImageView image) {
  for (std::size_t offset : FPT_CANDIDATE_OFFSETS) {
    if (magicAt(image, offset, FPT_MAGIC)) {
      return offset;
    }
  }
  return kNotFound;
}

bool readFptHeader(ImageView image, std::size_t offset,
                   FptHeaderInfo& header) {
  if (!magicAt(image, offset, FPT_MAGIC)) {
    return false;
  }

  header.offset = offset;
  std::memcpy(header.magic.data(), image.data + offset, FPT_MAGIC.size());
  readU32Le(image, offset + 4, header.entry_count);
  header.header_version = image.data[offset + 8];
  header.header_length = image.data[offset + 9];
  header.checksum = image.data[offset + 10];

  std::size_t checksum_length = FPT_HEADER_SIZE;
  if (static_cast<std::uint64_t>(offset) + header.header_length <=
      image.size) {
    checksum_length = header.header_length;
  }
  header.checksum_residue =
      arithmeticChecksumResidue(image.data + offset, checksum_length);
  header.checksum_valid = header.checksum_residue == 0;
  return true;
}

struct Mn2Candidate {
  std::size_t offset;
  std::uint64_t available_end;
};

// Parses the canonical MN2 header and fixed-size SHA-256 record table.
// Returns true when the header and table bytes are inside the supplied bound.
// Structural record problems are returned in |issues| so callers can still
// inspect the decoded records.
bool parseMn2Manifest(ImageView image, std::size_t offset,
                      std::uint64_t available_end, Mn2ManifestInfo& manifest,
                      std::vector<Issue>& issues) {
  manifest = Mn2ManifestInfo{};
  manifest.offset = offset;

  const std::uint64_t header_end =
      static_cast<std::uint64_t>(offset) + MN2_HEADER_SIZE;
  if (header_end > image.size || header_end > available_end ||
      !magicAt(image, offset, MN2_MAGIC)) {
    addIssue(issues, IssueCode::Mn2HeaderTruncated,
             "MN2 manifest header is truncated or outside its declared "
             "partition range",
             offset);
    return false;
  }

  std::memcpy(manifest.magic.data(), image.data + offset, MN2_MAGIC.size());
  readU32Le(image, offset + 4, manifest.version);
  readU32Le(image, offset + 8, manifest.record_count);
  readU32Le(image, offset + 12, manifest.hash_table_offset);
  readU32Le(image, offset + 16, manifest.record_size);
  readU32Le(image, offset + 20, manifest.hash_table_length);
  readU32Le(image, offset + 28, manifest.flags);

  bool layout_valid = true;
  if (manifest.version != MN2_MANIFEST_VERSION) {
    layout_valid = false;
    addIssue(issues, IssueCode::Mn2HeaderLayoutInvalid,
             "Unsupported MN2 manifest version: " +
                 std::to_string(manifest.version),
             offset + 4);
  }
  if (manifest.hash_table_offset < MN2_HEADER_SIZE) {
    layout_valid = false;
    addIssue(issues, IssueCode::Mn2HeaderLayoutInvalid,
             "MN2 hash table offset overlaps the manifest header",
             offset + 12);
  }
  if (manifest.record_size != MN2_HASH_RECORD_SIZE) {
    layout_valid = false;
    addIssue(issues, IssueCode::Mn2HeaderLayoutInvalid,
             "MN2 hash record size is not the supported 48 bytes: " +
                 std::to_string(manifest.record_size),
             offset + 16);
  }

  const std::uint64_t declared_table_bytes =
      static_cast<std::uint64_t>(manifest.record_count) *
      manifest.record_size;
  if (declared_table_bytes != manifest.hash_table_length) {
    layout_valid = false;
    addIssue(issues, IssueCode::Mn2HeaderLayoutInvalid,
             "MN2 hash table length does not equal record_count * "
             "record_size",
             offset + 20);
  }

  const std::uint64_t table_start =
      static_cast<std::uint64_t>(offset) + manifest.hash_table_offset;
  const std::uint64_t table_end = table_start + manifest.hash_table_length;
  const bool table_bounds_ok =
      table_start >= static_cast<std::uint64_t>(offset) &&
      table_start <= available_end && table_end <= available_end &&
      table_end <= image.size;
  if (!table_bounds_ok) {
    addIssue(issues, IssueCode::Mn2HashTableTruncated,
             "MN2 module hash table extends beyond the manifest/partition "
             "boundary",
             static_cast<std::size_t>(
                 std::min<std::uint64_t>(table_start, image.size)));
    return false;
  }

  if (layout_valid && manifest.record_size == MN2_HASH_RECORD_SIZE &&
      manifest.hash_table_length ==
          static_cast<std::uint32_t>(
              static_cast<std::uint64_t>(manifest.record_count) *
              MN2_HASH_RECORD_SIZE)) {
    for (std::uint32_t i = 0; i < manifest.record_count; ++i) {
      const std::size_t record_offset =
          static_cast<std::size_t>(table_start) +
          static_cast<std::size_t>(i) * MN2_HASH_RECORD_SIZE;
      Mn2RecordInfo record;
      record.offset = record_offset;

      std::array<char, MN2_RECORD_NAME_SIZE> name_bytes{};
      std::memcpy(name_bytes.data(), image.data + record_offset,
                  MN2_RECORD_NAME_SIZE);
      record.name = fixedNameToString(name_bytes);
      readU32Le(image, record_offset + 12, record.record_length);
      std::memcpy(record.expected_sha256.data(),
                  image.data + record_offset + 16,
                  SHA256_DIGEST_SIZE);
      record.length_valid =
          record.record_length == MN2_HASH_RECORD_SIZE;
      if (!record.length_valid) {
        addIssue(issues, IssueCode::Mn2RecordLengthInvalid,
                 "MN2 hash record '" + record.name +
                     "' declares metadata entry length " +
                     std::to_string(record.record_length) +
                     " instead of " +
                     std::to_string(MN2_HASH_RECORD_SIZE),
                 record_offset + 12);
      }
      manifest.records.push_back(std::move(record));
    }
  }

  manifest.structurally_valid = issues.empty();
  return true;
}

void detectFptOverlaps(const std::vector<FptEntryInfo>& partitions,
                       std::vector<Issue>& issues) {
  std::vector<std::size_t> valid_indices;
  valid_indices.reserve(partitions.size());
  for (std::size_t i = 0; i < partitions.size(); ++i) {
    if (partitions[i].range_valid) {
      valid_indices.push_back(i);
    }
  }

  std::sort(valid_indices.begin(), valid_indices.end(),
            [&](std::size_t lhs, std::size_t rhs) {
              if (partitions[lhs].offset != partitions[rhs].offset) {
                return partitions[lhs].offset < partitions[rhs].offset;
              }
              return lhs < rhs;
            });

  if (valid_indices.empty()) {
    return;
  }

  std::size_t max_end_index = valid_indices.front();
  for (std::size_t position = 1; position < valid_indices.size();
       ++position) {
    const std::size_t current_index = valid_indices[position];
    const FptEntryInfo& current = partitions[current_index];
    const FptEntryInfo& owner = partitions[max_end_index];

    if (static_cast<std::uint64_t>(current.offset) < owner.end_offset) {
      addIssue(
          issues, IssueCode::FptPartitionOverlap,
          "FPT partitions '" + owner.name +
              "' [" + std::to_string(owner.offset) + ", " +
              std::to_string(owner.end_offset) + ") and '" +
              current.name + "' [" + std::to_string(current.offset) + ", " +
              std::to_string(current.end_offset) + ") overlap",
          current.offset);
    }

    if (current.end_offset > owner.end_offset) {
      max_end_index = current_index;
    }
  }
}

void detectCpdOverlaps(const CodePartitionReport& partition_report,
                      std::uint64_t directory_start,
                      std::uint64_t directory_end,
                      std::vector<Issue>& issues) {
  const std::vector<CpdModuleInfo>& modules = partition_report.modules;
  std::vector<std::size_t> valid_indices;
  valid_indices.reserve(modules.size());
  for (std::size_t i = 0; i < modules.size(); ++i) {
    if (modules[i].range_within_partition) {
      valid_indices.push_back(i);
    }
  }

  for (const CpdModuleInfo& module : modules) {
    if (!module.range_within_partition) {
      continue;
    }
    if (module.absolute_offset < directory_end &&
        directory_start < module.end_offset) {
      addIssue(issues, IssueCode::CpdModuleOverlap,
               "CPD module '" + module.name +
                   "' overlaps the CPD header/directory bytes",
               static_cast<std::size_t>(module.absolute_offset));
    }
  }

  std::sort(valid_indices.begin(), valid_indices.end(),
            [&](std::size_t lhs, std::size_t rhs) {
              if (modules[lhs].absolute_offset !=
                  modules[rhs].absolute_offset) {
                return modules[lhs].absolute_offset <
                       modules[rhs].absolute_offset;
              }
              return lhs < rhs;
            });

  if (valid_indices.empty()) {
    return;
  }

  std::size_t max_end_index = valid_indices.front();
  for (std::size_t position = 1; position < valid_indices.size();
       ++position) {
    const std::size_t current_index = valid_indices[position];
    const CpdModuleInfo& current = modules[current_index];
    const CpdModuleInfo& owner = modules[max_end_index];

    if (current.absolute_offset < owner.end_offset) {
      addIssue(
          issues, IssueCode::CpdModuleOverlap,
          "CPD modules '" + owner.name +
              "' [" + std::to_string(owner.absolute_offset) + ", " +
              std::to_string(owner.end_offset) + ") and '" +
              current.name + "' [" +
              std::to_string(current.absolute_offset) + ", " +
              std::to_string(current.end_offset) + ") overlap",
          static_cast<std::size_t>(current.absolute_offset));
    }

    if (current.end_offset > owner.end_offset) {
      max_end_index = current_index;
    }
  }
}

void crossCheckManifest(ImageView image,
                        const VerificationOptions& options,
                        const Sha256Callback& callback,
                        CodePartitionReport& partition_report,
                        std::vector<Issue>& issues) {
  if (!partition_report.manifest_present) {
    return;
  }

  const Mn2ManifestInfo& manifest = partition_report.manifest;
  std::map<std::string, std::size_t> manifest_first_record;
  for (std::size_t i = 0; i < manifest.records.size(); ++i) {
    const Mn2RecordInfo& record = manifest.records[i];
    auto insertion = manifest_first_record.emplace(record.name, i);
    if (!insertion.second) {
      addIssue(issues, IssueCode::Mn2DuplicateName,
               "Duplicate MN2 hash record for module '" + record.name + "'",
               record.offset);
    }
  }

  std::map<std::string, std::vector<std::size_t>> executable_by_name;
  for (std::size_t i = 0; i < partition_report.modules.size(); ++i) {
    const CpdModuleInfo& module = partition_report.modules[i];
    if (module.role == CpdEntryRole::Executable && !module.name.empty()) {
      executable_by_name[module.name].push_back(i);
    }
  }

  for (const Mn2RecordInfo& record : manifest.records) {
    if (executable_by_name.find(record.name) == executable_by_name.end()) {
      addIssue(issues, IssueCode::Mn2MissingManifestRecord,
               "MN2 hash table declares '" + record.name +
                   "' but no executable CPD module has that name",
               record.offset);
    }
  }

  bool callback_missing_reported = false;
  for (const CpdModuleInfo& module : partition_report.modules) {
    if (module.role != CpdEntryRole::Executable) {
      continue;
    }

    auto record_it = manifest_first_record.find(module.name);
    if (record_it == manifest_first_record.end()) {
      addIssue(issues, IssueCode::Mn2UnlistedExecutable,
               "Executable CPD module '" + module.name +
                   "' is not present in the MN2 hash table",
               static_cast<std::size_t>(module.absolute_offset));
      continue;
    }

    if (!module.range_within_partition) {
      continue;  // The boundary violation was already reported.
    }
    if (!options.verify_manifest_hashes) {
      continue;
    }

    if (!callback) {
      if (!callback_missing_reported) {
        addIssue(issues, IssueCode::Sha256CallbackMissing,
                 "SHA-256 callback is required to compare MN2 module hashes");
        callback_missing_reported = true;
      }
      continue;
    }

    Sha256Digest actual{};
    bool callback_succeeded = false;
    const std::uint8_t* module_bytes =
        image.data + static_cast<std::size_t>(module.absolute_offset);
    try {
      callback_succeeded =
          callback(module_bytes, module.length, actual);
    } catch (...) {
      callback_succeeded = false;
    }

    if (!callback_succeeded) {
      addIssue(issues, IssueCode::Sha256CallbackFailed,
               "SHA-256 callback failed for module '" + module.name + "'",
               static_cast<std::size_t>(module.absolute_offset));
      continue;
    }

    const Sha256Digest& expected =
        manifest.records[record_it->second].expected_sha256;
    if (actual != expected) {
      addIssue(
          issues, IssueCode::Mn2HashMismatch,
          "SHA-256 mismatch for module '" + module.name +
              "': MN2 declares " + toHex(expected) + ", computed " +
              toHex(actual),
          static_cast<std::size_t>(module.absolute_offset));
    }
  }
}

void processCodePartition(ImageView image,
                          const VerificationOptions& options,
                          const Sha256Callback& callback,
                          CodePartitionReport& partition_report,
                          std::vector<Issue>& issues,
                          std::vector<std::string>& warnings) {
  const FptEntryInfo& partition = partition_report.partition;
  const std::size_t partition_base = partition.offset;
  const std::uint64_t partition_end = partition.end_offset;

  if (!partition.range_valid) {
    return;  // The FPT range error was already reported.
  }
  if (static_cast<std::uint64_t>(partition_base) + CPD_HEADER_SIZE >
      partition_end) {
    addIssue(issues, IssueCode::CpdHeaderTruncated,
             "Code partition '" + partition.name +
                 "' is too small for a $CPD header",
             partition_base);
    return;
  }
  if (!magicAt(image, partition_base, CPD_MAGIC)) {
    addIssue(issues, IssueCode::CpdMagicNotFound,
             "Code partition '" + partition.name +
                 "' does not start with $CPD",
             partition_base);
    return;
  }

  partition_report.cpd_present = true;
  CpdHeaderInfo& cpd = partition_report.cpd;
  cpd.offset = partition_base;
  std::memcpy(cpd.magic.data(), image.data + partition_base,
              CPD_MAGIC.size());
  readU32Le(image, partition_base + 4, cpd.entry_count);
  cpd.header_version = image.data[partition_base + 8];
  cpd.header_length = image.data[partition_base + 9];
  cpd.checksum = image.data[partition_base + 10];

  const std::uint64_t cpd_header_end =
      static_cast<std::uint64_t>(partition_base) + cpd.header_length;
  const bool cpd_header_bounds_ok =
      cpd.header_length >= CPD_HEADER_SIZE &&
      cpd_header_end <= partition_end;
  cpd.checksum_residue = arithmeticChecksumResidue(
      image.data + partition_base,
      cpd_header_bounds_ok ? cpd.header_length : CPD_HEADER_SIZE);
  cpd.checksum_valid = cpd.checksum_residue == 0;

  if (cpd.header_version != CPD_HEADER_VERSION) {
    addIssue(issues, IssueCode::CpdUnsupportedVersion,
             "Unsupported CPD header version: " +
                 std::to_string(cpd.header_version),
             partition_base + 8);
  }
  if (!cpd_header_bounds_ok) {
    addIssue(issues, IssueCode::CpdHeaderLengthInvalid,
             "CPD header length is invalid or escapes its FPT partition",
             partition_base + 9);
    return;
  }
  if (options.verify_cpd_checksum && !cpd.checksum_valid) {
    addIssue(issues, IssueCode::CpdChecksumMismatch,
             "CPD header arithmetic checksum residue is " +
                 std::to_string(cpd.checksum_residue) +
                 " (expected 0 modulo 256)",
             partition_base + 10);
  }

  const std::uint64_t directory_start = cpd_header_end;
  const std::uint64_t directory_bytes =
      static_cast<std::uint64_t>(cpd.entry_count) * CPD_ENTRY_SIZE;
  const std::uint64_t directory_end = directory_start + directory_bytes;
  if (directory_start > partition_end ||
      directory_bytes > partition_end - directory_start) {
    addIssue(issues, IssueCode::CpdEntryTableTruncated,
             "CPD entry table extends beyond its FPT partition boundary",
             partition_base + FPT_HEADER_SIZE);
    return;
  }

  partition_report.modules.reserve(cpd.entry_count);
  std::unordered_map<std::string, std::size_t> first_cpd_name;
  for (std::uint32_t i = 0; i < cpd.entry_count; ++i) {
    const std::size_t entry_offset =
        static_cast<std::size_t>(directory_start) +
        static_cast<std::size_t>(i) * CPD_ENTRY_SIZE;
    CpdModuleInfo module;
    module.index = i;

    std::array<char, MN2_RECORD_NAME_SIZE> name_bytes{};
    std::memcpy(name_bytes.data(), image.data + entry_offset,
                MN2_RECORD_NAME_SIZE);
    module.name_bytes = name_bytes;
    module.name = fixedNameToString(name_bytes);

    std::uint32_t offset_flags = 0;
    std::uint32_t module_length = 0;
    std::uint32_t role_raw = 0;
    readU32Le(image, entry_offset + 12, offset_flags);
    readU32Le(image, entry_offset + 16, module_length);
    readU32Le(image, entry_offset + 20, role_raw);

    module.raw_offset_flags = offset_flags;
    module.relative_offset =
        offset_flags & CPD_OFFSET_MASK;
    module.compression_flags =
        (offset_flags >> CPD_COMPRESSION_FLAG_SHIFT) &
        CPD_COMPRESSION_FLAG_MASK;
    module.length = module_length;

    if (role_raw == static_cast<std::uint32_t>(CpdEntryRole::Executable) ||
        role_raw == static_cast<std::uint32_t>(CpdEntryRole::Manifest) ||
        role_raw == static_cast<std::uint32_t>(CpdEntryRole::Metadata)) {
      module.role = static_cast<CpdEntryRole>(role_raw);
    } else {
      addIssue(issues, IssueCode::CpdEntryLayoutInvalid,
               "CPD entry '" + module.name +
                   "' has an unknown role/type field: " +
                   std::to_string(role_raw),
               entry_offset + 20);
      module.role = CpdEntryRole::Executable;
    }

    module.absolute_offset =
        static_cast<std::uint64_t>(partition_base) +
        module.relative_offset;
    module.end_offset = module.absolute_offset + module.length;
    module.range_within_partition =
        module.absolute_offset >= partition_base &&
        module.end_offset <= partition_end &&
        module.end_offset <= image.size;

    if (!module.range_within_partition) {
      addIssue(
          issues, IssueCode::CpdModuleOutOfPartition,
          "CPD module '" + module.name + "' relative offset 0x" +
              [](std::uint32_t value) {
                char buffer[16];
                std::snprintf(buffer, sizeof(buffer), "%08x", value);
                return std::string(buffer);
              }(module.relative_offset) +
              " length " + std::to_string(module.length) +
              " escapes code partition [" +
              std::to_string(partition_base) + ", " +
              std::to_string(partition_end) + ")",
          static_cast<std::size_t>(std::min<std::uint64_t>(
              module.absolute_offset, image.size)));
    }

    if (!module.name.empty()) {
      auto insertion = first_cpd_name.emplace(module.name, i);
      if (!insertion.second) {
        addIssue(issues, IssueCode::CpdDuplicateModuleName,
                 "Duplicate CPD module name '" + module.name + "'",
                 static_cast<std::size_t>(module.absolute_offset));
      }
    }

    partition_report.modules.push_back(std::move(module));
  }

  detectCpdOverlaps(partition_report, partition_base, directory_end,
                    issues);

  std::vector<Mn2Candidate> candidates;
  for (const CpdModuleInfo& module : partition_report.modules) {
    if (module.role == CpdEntryRole::Manifest || module.name == "$MN2") {
      if (module.absolute_offset <= image.size) {
        candidates.push_back(
            Mn2Candidate{static_cast<std::size_t>(module.absolute_offset),
                         module.range_within_partition
                             ? module.end_offset
                             : partition_end});
      }
    }
  }

  if (candidates.empty()) {
    for (std::size_t position = partition_base;
         position + MN2_HEADER_SIZE <= image.size &&
         static_cast<std::uint64_t>(position) + MN2_HEADER_SIZE <=
             partition_end;
         ++position) {
      if (magicAt(image, position, MN2_MAGIC)) {
        candidates.push_back(Mn2Candidate{position, partition_end});
      }
    }
  }

  if (candidates.empty()) {
    addIssue(issues, IssueCode::Mn2MagicNotFound,
             "Code partition '" + partition.name +
                 "' has no $MN2 manifest descriptor or magic",
             partition_base);
    return;
  }

  Mn2ManifestInfo selected_manifest;
  std::vector<Issue> selected_issues;
  bool selected = false;
  bool has_failed_candidate = false;
  Mn2ManifestInfo failed_manifest;
  std::vector<Issue> failed_issues;

  for (const Mn2Candidate& candidate : candidates) {
    Mn2ManifestInfo candidate_manifest;
    std::vector<Issue> candidate_issues;
    const bool usable =
        parseMn2Manifest(image, candidate.offset, candidate.available_end,
                         candidate_manifest, candidate_issues);
    if (usable) {
      selected_manifest = std::move(candidate_manifest);
      selected_issues = std::move(candidate_issues);
      selected = true;
      break;
    }
    if (!has_failed_candidate) {
      failed_manifest = std::move(candidate_manifest);
      failed_issues = std::move(candidate_issues);
      has_failed_candidate = true;
    }
  }

  if (!selected) {
    for (Issue& issue : failed_issues) {
      issues.push_back(std::move(issue));
    }
    if (failed_issues.empty()) {
      addIssue(issues, IssueCode::Mn2MagicNotFound,
               "No usable $MN2 manifest candidate in code partition",
               candidates.front().offset);
    }
    return;
  }

  if (candidates.size() > 1) {
    warnings.push_back(
        "Multiple $MN2 candidates were present; selected the first "
        "structurally reachable manifest at offset " +
        std::to_string(selected_manifest.offset));
  }

  partition_report.manifest_present = true;
  partition_report.manifest = std::move(selected_manifest);
  for (Issue& issue : selected_issues) {
    issues.push_back(std::move(issue));
  }

  crossCheckManifest(image, options, callback, partition_report, issues);
}

}  // namespace

std::uint8_t arithmeticChecksumResidue(const std::uint8_t* bytes,
                                        std::size_t length) {
  std::uint8_t residue = 0;
  for (std::size_t i = 0; i < length; ++i) {
    residue = static_cast<std::uint8_t>(residue + bytes[i]);
  }
  return residue;
}

std::string fixedNameToString(const std::array<char, 4>& name) {
  return decodeFixedName(name.data(), name.size());
}

std::string fixedNameToString(
    const std::array<char, MN2_RECORD_NAME_SIZE>& name) {
  return decodeFixedName(name.data(), name.size());
}

bool VerificationReport::has_issue(IssueCode code) const {
  return std::any_of(issues.begin(), issues.end(),
                     [code](const Issue& issue) { return issue.code == code; });
}

std::vector<std::string> VerificationReport::issue_messages() const {
  std::vector<std::string> result;
  result.reserve(issues.size());
  for (const Issue& issue : issues) {
    result.push_back(issue.message);
  }
  return result;
}

VerificationReport verifyImage(ImageView image,
                               const Sha256Callback& sha256,
                               const VerificationOptions& options) {
  VerificationReport report;

  if (image.data == nullptr || image.size == 0) {
    addIssue(report.issues, IssueCode::ImageEmpty,
             "SPI flash image slice is empty");
    report.valid = false;
    return report;
  }

  const std::size_t fpt_offset = findFptOffset(image);
  if (fpt_offset == kNotFound) {
    addIssue(report.issues, IssueCode::FptMagicNotFound,
             "No $FPT header found at candidate offsets 0x00 or 0x10");
    report.valid = false;
    return report;
  }
  report.fpt_offset = fpt_offset;

  FptHeaderInfo& fpt = report.fpt;
  if (!readFptHeader(image, fpt_offset, fpt)) {
    addIssue(report.issues, IssueCode::FptHeaderTruncated,
             "$FPT fixed header is truncated", fpt_offset);
    report.valid = false;
    return report;
  }

  const std::uint64_t fpt_header_end =
      static_cast<std::uint64_t>(fpt_offset) + fpt.header_length;
  const bool fpt_header_bounds_ok =
      fpt.header_length >= FPT_HEADER_SIZE &&
      fpt_header_end <= image.size;

  if (fpt.header_version != FPT_HEADER_VERSION) {
    addIssue(report.issues, IssueCode::FptUnsupportedVersion,
             "Unsupported FPT header version: " +
                 std::to_string(fpt.header_version),
             fpt_offset + 8);
  }
  if (!fpt_header_bounds_ok) {
    addIssue(report.issues, IssueCode::FptHeaderLengthInvalid,
             "FPT header length is invalid or escapes the image",
             fpt_offset + 9);
  }
  if (options.verify_fpt_checksum && !fpt.checksum_valid) {
    addIssue(report.issues, IssueCode::FptChecksumMismatch,
             "FPT arithmetic checksum residue is " +
                 std::to_string(fpt.checksum_residue) +
                 " (header byte sum modulo 256 must be zero)",
             fpt_offset + 10);
  }

  const std::uint64_t table_start = fpt_header_end;
  const std::uint64_t table_bytes =
      static_cast<std::uint64_t>(fpt.entry_count) * FPT_ENTRY_SIZE;
  const bool table_bounds_ok =
      fpt_header_bounds_ok && table_start <= image.size &&
      table_bytes <= image.size - table_start;
  if (!table_bounds_ok) {
    addIssue(report.issues, IssueCode::FptEntryTableTruncated,
             "FPT entry table is truncated or its count/length overflows "
             "the image",
             fpt_offset + FPT_HEADER_SIZE);
  }

  if (table_bounds_ok) {
    report.partitions.reserve(fpt.entry_count);
    for (std::uint32_t i = 0; i < fpt.entry_count; ++i) {
      const std::size_t entry_offset =
          static_cast<std::size_t>(table_start) +
          static_cast<std::size_t>(i) * FPT_ENTRY_SIZE;
      FptEntryInfo entry;
      entry.index = i;
      std::memcpy(entry.name_bytes.data(), image.data + entry_offset,
                  FPT_MAGIC.size());
      entry.name = fixedNameToString(entry.name_bytes);
      readU32Le(image, entry_offset + 4, entry.offset);
      readU32Le(image, entry_offset + 8, entry.length);
      readU32Le(image, entry_offset + 12, entry.type_flags);
      entry.is_code = isCodeType(entry.type_flags);

      const std::uint64_t mathematical_end =
          static_cast<std::uint64_t>(entry.offset) + entry.length;
      entry.end_offset = mathematical_end;
      if (mathematical_end > 0xFFFFFFFFULL) {
        entry.range_valid = false;
        addIssue(report.issues, IssueCode::FptRangeWrap,
                "FPT partition '" + entry.name +
                    "' offset/length sum wraps the 32-bit address space",
                entry_offset + 4);
      } else if (mathematical_end > image.size) {
        entry.range_valid = false;
        addIssue(report.issues, IssueCode::FptRangeOutOfImage,
                "FPT partition '" + entry.name + "' range [" +
                    std::to_string(entry.offset) + ", " +
                    std::to_string(mathematical_end) +
                    ") exceeds image size " + std::to_string(image.size),
                entry.offset);
      } else {
        entry.range_valid = true;
      }

      report.partitions.push_back(std::move(entry));
    }

    detectFptOverlaps(report.partitions, report.issues);
  }

  for (const FptEntryInfo& partition : report.partitions) {
    if (!partition.is_code) {
      continue;
    }
    CodePartitionReport code_report;
    code_report.partition = partition;
    processCodePartition(image, options, sha256, code_report,
                          report.issues, report.warnings);
    report.code_partitions.push_back(std::move(code_report));
  }

  if (options.require_code_partition && report.code_partitions.empty()) {
    addIssue(report.issues, IssueCode::CodePartitionMissing,
             "FPT contains no partition marked as code type");
  }

  report.valid = report.issues.empty();
  return report;
}

VerificationReport verifyImage(const std::vector<std::uint8_t>& image,
                               const Sha256Callback& sha256,
                               const VerificationOptions& options) {
  return verifyImage(ImageView(image), sha256, options);
}

}  // namespace fwverify
