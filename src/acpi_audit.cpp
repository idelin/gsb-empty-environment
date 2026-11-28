#include "acpi_audit.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace acpi_audit {
namespace {

constexpr std::uint8_t kZeroOp = 0x00U;
constexpr std::uint8_t kOneOp = 0x01U;
constexpr std::uint8_t kNameOp = 0x08U;
constexpr std::uint8_t kBytePrefix = 0x0AU;
constexpr std::uint8_t kWordPrefix = 0x0BU;
constexpr std::uint8_t kDWordPrefix = 0x0CU;
constexpr std::uint8_t kStringPrefix = 0x0DU;
constexpr std::uint8_t kQWordPrefix = 0x0EU;
constexpr std::uint8_t kScopeOp = 0x10U;
constexpr std::uint8_t kMethodOp = 0x14U;
constexpr std::uint8_t kRootChar = 0x5CU;
constexpr std::uint8_t kParentPrefix = 0x5EU;
constexpr std::uint8_t kDualNamePrefix = 0x2EU;
constexpr std::uint8_t kMultiNamePrefix = 0x2FU;
constexpr std::uint8_t kExtOpPrefix = 0x5BU;
constexpr std::uint8_t kLoadTableOp = 0x1FU;
constexpr std::uint8_t kLoadOp = 0x20U;
constexpr std::uint8_t kOpRegionOp = 0x80U;
constexpr std::uint8_t kFieldOp = 0x81U;
constexpr std::uint8_t kDeviceOp = 0x82U;

std::uint16_t read_le16(const std::uint8_t* data) noexcept {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(data[0]) |
      static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t read_le32(const std::uint8_t* data) noexcept {
  std::uint32_t value = 0U;
  for (std::size_t index = 0U; index < 4U; ++index) {
    value |= static_cast<std::uint32_t>(data[index])
             << static_cast<unsigned int>(index * 8U);
  }
  return value;
}

std::uint64_t read_le64(const std::uint8_t* data) noexcept {
  std::uint64_t value = 0U;
  for (std::size_t index = 0U; index < 8U; ++index) {
    value |= static_cast<std::uint64_t>(data[index])
             << static_cast<unsigned int>(index * 8U);
  }
  return value;
}

bool checksum_is_zero(const std::uint8_t* data, std::size_t length) noexcept {
  std::uint8_t sum = 0U;
  for (std::size_t index = 0U; index < length; ++index) {
    sum = static_cast<std::uint8_t>(sum + data[index]);
  }
  return sum == 0U;
}

bool signature_is_printable(const std::uint8_t* data) noexcept {
  for (std::size_t index = 0U; index < 4U; ++index) {
    if (data[index] < 0x20U || data[index] > 0x7EU) {
      return false;
    }
  }
  return true;
}

std::string signature_string(const std::uint8_t* data) {
  return std::string(reinterpret_cast<const char*>(data), 4U);
}

void add_finding(AuditReport& report, FindingCode code, Severity severity,
                 std::string message, std::string table_signature = {},
                 std::uint64_t table_address = 0U,
                 std::size_t offset = 0U) {
  report.findings.push_back(Finding{code, severity, std::move(message),
                                    std::move(table_signature), table_address,
                                    offset});
}

void add_error(AuditReport& report, FindingCode code, std::string message,
               std::string table_signature = {},
               std::uint64_t table_address = 0U, std::size_t offset = 0U) {
  add_finding(report, code, Severity::Error, std::move(message),
              std::move(table_signature), table_address, offset);
}

bool read_exact(const MemoryReader& reader, std::uint64_t address,
                std::size_t length, std::vector<std::uint8_t>& output) {
  if (!reader || length == 0U) {
    return false;
  }
  try {
    output.resize(length);
    return reader(address, output.data(), length);
  } catch (...) {
    return false;
  }
}

bool range_does_not_wrap(std::uint64_t base, std::uint64_t length) noexcept {
  if (length == 0U) {
    return true;
  }
  return base <=
         std::numeric_limits<std::uint64_t>::max() - (length - 1U);
}

bool ranges_overlap(std::uint64_t first_base, std::uint64_t first_length,
                    std::uint64_t second_base,
                    std::uint64_t second_length) noexcept {
  if (first_length == 0U || second_length == 0U) {
    return false;
  }
  if (!range_does_not_wrap(first_base, first_length) ||
      !range_does_not_wrap(second_base, second_length)) {
    return true;
  }
  const std::uint64_t first_last = first_base + first_length - 1U;
  const std::uint64_t second_last = second_base + second_length - 1U;
  return first_base <= second_last && second_base <= first_last;
}

bool is_name_segment(const std::uint8_t* data) noexcept {
  const auto is_lead = [](std::uint8_t value) {
    return (value >= static_cast<std::uint8_t>('A') &&
            value <= static_cast<std::uint8_t>('Z')) ||
           value == static_cast<std::uint8_t>('_');
  };
  const auto is_tail = [&is_lead](std::uint8_t value) {
    return is_lead(value) ||
           (value >= static_cast<std::uint8_t>('0') &&
            value <= static_cast<std::uint8_t>('9'));
  };

  if (!is_lead(data[0])) {
    return false;
  }
  for (std::size_t index = 1U; index < 4U; ++index) {
    if (!is_tail(data[index])) {
      return false;
    }
  }
  return true;
}

std::string display_segment(const std::string& segment) {
  std::size_t length = segment.size();
  while (length > 1U && segment[length - 1U] == '_') {
    --length;
  }
  return segment.substr(0U, length);
}

std::string join_segments(const std::vector<std::string>& segments,
                          std::size_t begin) {
  std::string result;
  for (std::size_t index = begin; index < segments.size(); ++index) {
    if (!result.empty()) {
      result.push_back('.');
    }
    result += display_segment(segments[index]);
  }
  return result;
}

struct ParsedName {
  bool absolute = false;
  std::size_t parent_prefixes = 0U;
  std::vector<std::string> segments;
  std::size_t end = 0U;
  std::string text;
};

bool parse_name_string(const std::uint8_t* data, std::size_t begin,
                       std::size_t end, ParsedName& parsed) {
  parsed = ParsedName{};
  std::size_t position = begin;
  if (position >= end) {
    return false;
  }

  if (data[position] == kRootChar) {
    parsed.absolute = true;
    ++position;
  } else {
    while (position < end && data[position] == kParentPrefix) {
      ++parsed.parent_prefixes;
      ++position;
    }
  }

  if (position >= end) {
    if (parsed.absolute && parsed.parent_prefixes == 0U) {
      parsed.end = position;
      parsed.text = "\\";
      return true;
    }
    return false;
  }

  if (data[position] == 0x00U) {
    ++position;
  } else if (data[position] == kDualNamePrefix) {
    ++position;
    if (end - position < 8U) {
      return false;
    }
    for (std::size_t index = 0U; index < 2U; ++index) {
      if (!is_name_segment(data + position)) {
        return false;
      }
      parsed.segments.push_back(
          std::string(reinterpret_cast<const char*>(data + position), 4U));
      position += 4U;
    }
  } else if (data[position] == kMultiNamePrefix) {
    ++position;
    if (position >= end) {
      return false;
    }
    const std::size_t count = static_cast<std::size_t>(data[position]);
    ++position;
    if (count == 0U || count > (end - position) / 4U) {
      return false;
    }
    for (std::size_t index = 0U; index < count; ++index) {
      if (!is_name_segment(data + position)) {
        return false;
      }
      parsed.segments.push_back(
          std::string(reinterpret_cast<const char*>(data + position), 4U));
      position += 4U;
    }
  } else {
    if (end - position < 4U || !is_name_segment(data + position)) {
      return false;
    }
    parsed.segments.push_back(
        std::string(reinterpret_cast<const char*>(data + position), 4U));
    position += 4U;
  }

  parsed.end = position;
  if (parsed.absolute) {
    parsed.text.push_back('\\');
  } else {
    parsed.text.append(parsed.parent_prefixes, '^');
  }
  for (std::size_t index = 0U; index < parsed.segments.size(); ++index) {
    if (index != 0U) {
      parsed.text.push_back('.');
    }
    parsed.text += display_segment(parsed.segments[index]);
  }
  return true;
}

bool resolve_name(const ParsedName& name,
                  const std::vector<std::string>& current_scope,
                  std::vector<std::string>& resolved,
                  std::string& full_path) {
  resolved.clear();
  if (!name.absolute) {
    if (name.parent_prefixes > current_scope.size()) {
      return false;
    }
    resolved.assign(current_scope.begin(),
                    current_scope.end() -
                        static_cast<std::ptrdiff_t>(name.parent_prefixes));
  }
  resolved.insert(resolved.end(), name.segments.begin(), name.segments.end());
  full_path = "\\" + join_segments(resolved, 0U);
  return true;
}

bool parse_constant_integer(const std::uint8_t* data, std::size_t position,
                            std::size_t end, std::uint64_t& value,
                            std::size_t& next_position) {
  if (position >= end) {
    return false;
  }
  switch (data[position]) {
    case kZeroOp:
      value = 0U;
      next_position = position + 1U;
      return true;
    case kOneOp:
      value = 1U;
      next_position = position + 1U;
      return true;
    case kBytePrefix:
      if (end - position < 2U) {
        return false;
      }
      value = static_cast<std::uint64_t>(data[position + 1U]);
      next_position = position + 2U;
      return true;
    case kWordPrefix:
      if (end - position < 3U) {
        return false;
      }
      value = static_cast<std::uint64_t>(read_le16(data + position + 1U));
      next_position = position + 3U;
      return true;
    case kDWordPrefix:
      if (end - position < 5U) {
        return false;
      }
      value = static_cast<std::uint64_t>(read_le32(data + position + 1U));
      next_position = position + 5U;
      return true;
    case kQWordPrefix:
      if (end - position < 9U) {
        return false;
      }
      value = read_le64(data + position + 1U);
      next_position = position + 9U;
      return true;
    default:
      return false;
  }
}

bool dynamic_load_authorized(const AuditPolicy& policy,
                             const DynamicLoadInfo& load) {
  for (const DynamicLoadAuthorization& authorization :
       policy.allowed_dynamic_loads) {
    if (!authorization.table_signature.empty() &&
        authorization.table_signature != load.containing_table_signature) {
      continue;
    }
    if (authorization.table_address != 0U &&
        authorization.table_address != load.containing_table_address) {
      continue;
    }
    if (!authorization.match_any_offset &&
        authorization.aml_offset != load.aml_offset) {
      continue;
    }
    return true;
  }

  if (load.target.empty()) {
    return false;
  }
  if (load.is_load_table) {
    return std::find(policy.allowed_load_table_signatures.begin(),
                     policy.allowed_load_table_signatures.end(),
                     load.target) != policy.allowed_load_table_signatures.end();
  }
  return std::find(policy.allowed_load_paths.begin(),
                   policy.allowed_load_paths.end(),
                   load.target) != policy.allowed_load_paths.end();
}

class AmlParser {
 public:
  AmlParser(const std::vector<std::uint8_t>& table, const TableInfo& table_info,
            const AuditPolicy& policy, AuditReport& report)
      : data_(table),
        table_info_(table_info),
        policy_(policy),
        report_(report),
        body_start_(kStandardTableHeaderSize),
        body_end_(std::min(table.size(),
                           static_cast<std::size_t>(table_info.length))) {}

  void parse() {
    if (body_start_ < body_end_) {
      parse_range(body_start_, body_end_, {}, 0U);
      scan_dynamic_loads();
    }
  }

 private:
  void add_aml_finding(FindingCode code, Severity severity,
                       std::string message, std::size_t absolute_offset) {
    const std::size_t relative =
        absolute_offset >= body_start_ ? absolute_offset - body_start_ : 0U;
    add_finding(report_, code, severity, std::move(message),
                table_info_.signature, table_info_.address, relative);
  }

  std::size_t parse_container(std::size_t start, std::size_t opcode_length,
                              std::size_t parent_end,
                              const std::vector<std::string>& scope,
                              std::size_t depth, const std::string& kind,
                              bool has_trailing_byte, bool enter_scope) {
    const std::size_t pkg_length_offset = start + opcode_length;
    if (pkg_length_offset >= parent_end) {
      add_aml_finding(FindingCode::PkgLengthTruncated, Severity::Error,
                      kind + " has no PkgLength", start);
      return parent_end;
    }

    const PkgLengthResult pkg_length = decode_pkg_length(
        data_.data(), parent_end, pkg_length_offset);
    if (pkg_length.status == PkgLengthStatus::Truncated) {
      add_aml_finding(FindingCode::PkgLengthTruncated, Severity::Error,
                      kind + " has a truncated PkgLength", pkg_length_offset);
      return parent_end;
    }
    if (pkg_length.status == PkgLengthStatus::ReservedBitsSet) {
      add_aml_finding(FindingCode::PkgLengthReservedBits, Severity::Error,
                      kind + " PkgLength uses reserved lead-byte bits 4-5",
                      pkg_length_offset);
      return parent_end;
    }

    const std::size_t content_offset =
        pkg_length_offset + static_cast<std::size_t>(pkg_length.encoded_bytes);
    if (pkg_length.value <
            static_cast<std::uint32_t>(opcode_length) +
                static_cast<std::uint32_t>(pkg_length.encoded_bytes) ||
        static_cast<std::uint64_t>(pkg_length.value) >
            static_cast<std::uint64_t>(parent_end - start)) {
      add_aml_finding(FindingCode::PkgLengthOutOfBounds, Severity::Error,
                      kind + " PkgLength exceeds its parent", start);
      return parent_end;
    }

    const std::size_t package_end =
        start + static_cast<std::size_t>(pkg_length.value);
    if (content_offset > package_end) {
      add_aml_finding(FindingCode::PkgLengthOutOfBounds, Severity::Error,
                      kind + " PkgLength ends before its header", start);
      return package_end;
    }

    ParsedName name;
    if (!parse_name_string(data_.data(), content_offset, package_end, name)) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      kind + " has an invalid NameString", content_offset);
      return package_end;
    }
    if (name.segments.empty() && kind != "Scope") {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      kind + " requires a named namespace scope",
                      content_offset);
      return package_end;
    }

    std::vector<std::string> child_scope;
    std::string full_path;
    if (!resolve_name(name, scope, child_scope, full_path)) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      kind + " has excessive parent prefixes", content_offset);
      return package_end;
    }

    std::size_t term_list_offset = name.end;
    if (has_trailing_byte) {
      if (term_list_offset >= package_end) {
        add_aml_finding(FindingCode::InvalidContainer, Severity::Error,
                        kind + " is missing its flags byte", term_list_offset);
        return package_end;
      }
      ++term_list_offset;
    }

    if (!enter_scope) {
      return package_end;
    }
    if (depth >= policy_.max_container_depth) {
      add_aml_finding(FindingCode::NestingTooDeep, Severity::Error,
                      "maximum AML container depth exceeded", start);
      return package_end;
    }

    parse_range(term_list_offset, package_end, child_scope, depth + 1U);
    return package_end;
  }

  std::size_t parse_name_op(std::size_t start, std::size_t parent_end,
                            const std::vector<std::string>& scope) {
    ParsedName name;
    if (!parse_name_string(data_.data(), start + 1U, parent_end, name)) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      "NameOp has an invalid NameString", start + 1U);
      return parent_end;
    }
    if (name.segments.empty()) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      "NameOp requires a non-null NameString", start + 1U);
      return parent_end;
    }
    std::vector<std::string> unused_scope;
    std::string unused_path;
    if (!resolve_name(name, scope, unused_scope, unused_path)) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      "NameOp has excessive parent prefixes", start + 1U);
      return parent_end;
    }
    return name.end;
  }

  std::size_t parse_operation_region(
      std::size_t start, std::size_t parent_end,
      const std::vector<std::string>& scope) {
    const std::size_t name_offset = start + 2U;
    ParsedName name;
    if (!parse_name_string(data_.data(), name_offset, parent_end, name)) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      "OperationRegion has an invalid NameString", name_offset);
      return parent_end;
    }
    if (name.segments.empty()) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      "OperationRegion requires a non-null NameString",
                      name_offset);
      return parent_end;
    }

    std::vector<std::string> resolved;
    std::string region_path;
    if (!resolve_name(name, scope, resolved, region_path)) {
      add_aml_finding(FindingCode::InvalidNamePath, Severity::Error,
                      "OperationRegion has excessive parent prefixes",
                      name_offset);
      return parent_end;
    }

    std::size_t position = name.end;
    if (position >= parent_end) {
      add_aml_finding(FindingCode::InvalidOperationRegion, Severity::Error,
                      "OperationRegion is missing RegionSpace", position);
      return parent_end;
    }
    const std::uint8_t region_space = data_[position];
    ++position;

    std::uint64_t region_offset = 0U;
    std::uint64_t region_length = 0U;
    std::size_t next_position = position;
    const bool offset_ok = parse_constant_integer(
        data_.data(), position, parent_end, region_offset, next_position);
    const bool length_ok =
        offset_ok && parse_constant_integer(data_.data(), next_position,
                                            parent_end, region_length,
                                            next_position);
    if (!offset_ok || !length_ok) {
      const Severity severity =
          policy_.reject_nonconstant_region_operands ? Severity::Error
                                                     : Severity::Warning;
      add_aml_finding(
          FindingCode::NonConstantRegionOperand, severity,
          "OperationRegion offset/length is not a supported constant integer",
          position);
      OperationRegionInfo info;
      info.path = std::move(region_path);
      info.region_space = region_space;
      info.table_signature = table_info_.signature;
      info.table_address = table_info_.address;
      info.aml_offset = start - body_start_;
      info.operands_constant = false;
      report_.regions.push_back(std::move(info));
      return parent_end;
    }

    OperationRegionInfo info;
    info.path = std::move(region_path);
    info.region_space = region_space;
    info.offset = region_offset;
    info.length = region_length;
    info.table_signature = table_info_.signature;
    info.table_address = table_info_.address;
    info.aml_offset = start - body_start_;
    report_.regions.push_back(info);
    audit_region(info);
    return next_position;
  }

  void audit_region(const OperationRegionInfo& region) {
    if (region.region_space == 0x00U) {
      if (region.length != 0U &&
          !range_does_not_wrap(region.offset, region.length)) {
        add_aml_finding(
            FindingCode::SystemMemoryWrap, Severity::Error,
            "SystemMemory OperationRegion '" + region.path +
                "' wraps the 64-bit address space",
            body_start_ + region.aml_offset);
        return;
      }
      for (const AddressRange& protected_range :
           policy_.protected_physical_ranges) {
        if (protected_range.length != 0U &&
            !range_does_not_wrap(protected_range.base,
                                 protected_range.length)) {
          add_aml_finding(FindingCode::InvalidPolicyRange, Severity::Error,
                          "protected physical range '" + protected_range.name +
                              "' wraps the address space",
                          body_start_ + region.aml_offset);
          continue;
        }
        if (ranges_overlap(region.offset, region.length,
                           protected_range.base, protected_range.length)) {
          add_aml_finding(
              FindingCode::SystemMemoryOverlap, Severity::Error,
              "SystemMemory OperationRegion '" + region.path +
                  "' overlaps protected range '" + protected_range.name + "'",
              body_start_ + region.aml_offset);
        }
      }
      return;
    }

    if (region.region_space != 0x01U) {
      return;
    }

    if (region.length != 0U) {
      if (!range_does_not_wrap(region.offset, region.length)) {
        add_aml_finding(FindingCode::SystemIoOutOfRange, Severity::Error,
                        "SystemIO OperationRegion '" + region.path +
                            "' wraps the 64-bit address space",
                        body_start_ + region.aml_offset);
        return;
      }
      const std::uint64_t last = region.offset + region.length - 1U;
      if (last > 0xFFFFU) {
        add_aml_finding(FindingCode::SystemIoOutOfRange, Severity::Error,
                        "SystemIO OperationRegion '" + region.path +
                            "' extends beyond the 16-bit I/O port space",
                        body_start_ + region.aml_offset);
        return;
      }
    }

    for (const AddressRange& denied_range : policy_.denied_io_port_ranges) {
      if (denied_range.length != 0U &&
          !range_does_not_wrap(denied_range.base, denied_range.length)) {
        add_aml_finding(FindingCode::InvalidPolicyRange, Severity::Error,
                        "denied I/O range '" + denied_range.name +
                            "' wraps the address space",
                        body_start_ + region.aml_offset);
        continue;
      }
      if (ranges_overlap(region.offset, region.length, denied_range.base,
                         denied_range.length)) {
        add_aml_finding(
            FindingCode::SystemIoRestricted, Severity::Error,
            "SystemIO OperationRegion '" + region.path +
                "' overlaps restricted port range '" + denied_range.name + "'",
            body_start_ + region.aml_offset);
      }
    }
  }

  static std::string load_table_signature(const std::vector<std::uint8_t>& data,
                                          std::size_t content,
                                          std::size_t body_end) {
    if (content >= body_end || data[content] != kStringPrefix) {
      return {};
    }
    ++content;
    std::string result;
    constexpr std::size_t kMaximumSignatureLength = 64U;
    while (content < body_end && result.size() < kMaximumSignatureLength &&
           data[content] != 0U) {
      result.push_back(static_cast<char>(data[content]));
      ++content;
    }
    return result;
  }

  static std::string load_name_path(const std::vector<std::uint8_t>& data,
                                    std::size_t content,
                                    std::size_t body_end) {
    ParsedName parsed;
    if (!parse_name_string(data.data(), content, body_end, parsed)) {
      return {};
    }
    return parsed.text;
  }

  void scan_dynamic_loads() {
    std::size_t position = body_start_;
    while (position + 1U < body_end_) {
      if (data_[position] != kExtOpPrefix) {
        ++position;
        continue;
      }

      const std::uint8_t extended_opcode = data_[position + 1U];
      if (extended_opcode != kLoadTableOp && extended_opcode != kLoadOp) {
        ++position;
        continue;
      }

      DynamicLoadInfo load;
      load.is_load_table = extended_opcode == kLoadTableOp;
      load.containing_table_signature = table_info_.signature;
      load.containing_table_address = table_info_.address;
      load.aml_offset = position - body_start_;
      if (load.is_load_table) {
        load.target = load_table_signature(data_, position + 2U, body_end_);
      } else {
        load.target = load_name_path(data_, position + 2U, body_end_);
      }
      load.authorized = dynamic_load_authorized(policy_, load);

      if (!load.authorized) {
        const std::string kind = load.is_load_table ? "LoadTable" : "Load";
        std::string target_suffix;
        if (!load.target.empty()) {
          target_suffix = " targeting '" + load.target + "'";
        }
        add_aml_finding(FindingCode::UnauthorizedDynamicLoad, Severity::Error,
                        kind + " opcode is not whitelisted" + target_suffix,
                        position);
      }
      report_.dynamic_loads.push_back(std::move(load));
      position += 2U;
    }
  }

  void parse_range(std::size_t begin, std::size_t end,
                   const std::vector<std::string>& scope, std::size_t depth) {
    std::size_t position = begin;
    while (position < end) {
      const std::uint8_t opcode = data_[position];
      if (opcode == kExtOpPrefix) {
        if (position + 1U >= end) {
          add_aml_finding(FindingCode::InvalidContainer, Severity::Error,
                          "truncated extended AML opcode", position);
          ++position;
          continue;
        }
        const std::uint8_t extended = data_[position + 1U];
        if (extended == kDeviceOp) {
          position =
              parse_container(position, 2U, end, scope, depth, "Device", false,
                              true);
        } else if (extended == kOpRegionOp) {
          position = parse_operation_region(position, end, scope);
        } else if (extended == kFieldOp) {
          position =
              parse_container(position, 2U, end, scope, depth, "Field", true,
                              false);
        } else {
          position += 2U;
        }
        continue;
      }

      if (opcode == kScopeOp) {
        position = parse_container(position, 1U, end, scope, depth, "Scope",
                                   false, true);
      } else if (opcode == kMethodOp) {
        position = parse_container(position, 1U, end, scope, depth, "Method",
                                   true, true);
      } else if (opcode == kNameOp) {
        position = parse_name_op(position, end, scope);
      } else {
        ++position;
      }
    }
  }

  const std::vector<std::uint8_t>& data_;
  const TableInfo& table_info_;
  const AuditPolicy& policy_;
  AuditReport& report_;
  std::size_t body_start_;
  std::size_t body_end_;
};

void audit_xsdt(std::uint64_t xsdt_address, const MemoryReader& reader,
                const AuditPolicy& policy, AuditReport& report) {
  std::vector<std::uint8_t> header;
  if (!read_exact(reader, xsdt_address, kStandardTableHeaderSize, header)) {
    add_error(report, FindingCode::TableReadFailure,
              "failed to read the XSDT header", "XSDT", xsdt_address);
    return;
  }
  if (!signature_is_printable(header.data()) ||
      signature_string(header.data()) != "XSDT") {
    add_error(report, FindingCode::InvalidXsdtSignature,
              "XSDT signature is not \"XSDT\"", "XSDT", xsdt_address);
    return;
  }

  TableInfo xsdt_info;
  xsdt_info.signature = signature_string(header.data());
  xsdt_info.address = xsdt_address;
  xsdt_info.length = read_le32(header.data() + 4U);
  xsdt_info.revision = header[8U];

  if (xsdt_info.length < kStandardTableHeaderSize) {
    add_error(report, FindingCode::InvalidXsdtLength,
              "XSDT length is smaller than the 36-byte table header", "XSDT",
              xsdt_address);
    report.tables.push_back(xsdt_info);
    return;
  }
  if ((xsdt_info.length - kStandardTableHeaderSize) % 8U != 0U) {
    add_error(report, FindingCode::InvalidXsdtEntryAlignment,
              "XSDT payload is not an array of 64-bit pointers", "XSDT",
              xsdt_address);
    report.tables.push_back(xsdt_info);
    return;
  }
  if (static_cast<std::size_t>(xsdt_info.length) > policy.max_table_length) {
    add_error(report, FindingCode::InvalidXsdtLength,
              "XSDT length exceeds the configured maximum", "XSDT",
              xsdt_address);
    report.tables.push_back(xsdt_info);
    return;
  }

  std::vector<std::uint8_t> xsdt;
  if (!read_exact(reader, xsdt_address,
                  static_cast<std::size_t>(xsdt_info.length), xsdt)) {
    add_error(report, FindingCode::TableReadFailure,
              "failed to read the complete XSDT", "XSDT", xsdt_address);
    report.tables.push_back(xsdt_info);
    return;
  }
  xsdt_info.checksum_valid =
      checksum_is_zero(xsdt.data(), xsdt.size());
  report.tables.push_back(xsdt_info);
  if (!xsdt_info.checksum_valid) {
    add_error(report, FindingCode::InvalidTableChecksum,
              "XSDT checksum does not sum to zero", "XSDT", xsdt_address);
    return;
  }

  const std::size_t entry_count =
      (xsdt.size() - kStandardTableHeaderSize) / 8U;
  if (entry_count > policy.max_xsdt_entries) {
    add_error(report, FindingCode::TooManyXsdtEntries,
              "XSDT contains more entries than the configured maximum", "XSDT",
              xsdt_address);
    return;
  }

  bool dsdt_seen = false;
  for (std::size_t index = 0U; index < entry_count; ++index) {
    const std::size_t entry_offset =
        kStandardTableHeaderSize + index * 8U;
    const std::uint64_t table_address =
        read_le64(xsdt.data() + entry_offset);

    std::vector<std::uint8_t> table_header;
    if (!read_exact(reader, table_address, kStandardTableHeaderSize,
                    table_header)) {
      add_error(report, FindingCode::TableReadFailure,
                "failed to read a table header referenced by the XSDT", "XSDT",
                table_address, entry_offset);
      continue;
    }
    if (!signature_is_printable(table_header.data())) {
      add_error(report, FindingCode::InvalidTableSignature,
                "referenced table has a non-printable signature", "",
                table_address, entry_offset);
      continue;
    }

    TableInfo table_info;
    table_info.signature = signature_string(table_header.data());
    table_info.address = table_address;
    table_info.length = read_le32(table_header.data() + 4U);
    table_info.revision = table_header[8U];

    if (table_info.length < kStandardTableHeaderSize) {
      add_error(report, FindingCode::InvalidTableLength,
                "table length is smaller than the 36-byte header",
                table_info.signature, table_address, entry_offset);
      report.tables.push_back(table_info);
      continue;
    }
    if (static_cast<std::size_t>(table_info.length) > policy.max_table_length) {
      add_error(report, FindingCode::InvalidTableLength,
                "table length exceeds the configured maximum",
                table_info.signature, table_address, entry_offset);
      report.tables.push_back(table_info);
      continue;
    }

    std::vector<std::uint8_t> table;
    if (!read_exact(reader, table_address,
                    static_cast<std::size_t>(table_info.length), table)) {
      add_error(report, FindingCode::TableReadFailure,
                "failed to read the complete table", table_info.signature,
                table_address, entry_offset);
      report.tables.push_back(table_info);
      continue;
    }
    table_info.checksum_valid =
        checksum_is_zero(table.data(), table.size());
    report.tables.push_back(table_info);
    if (!table_info.checksum_valid) {
      add_error(report, FindingCode::InvalidTableChecksum,
                "table checksum does not sum to zero", table_info.signature,
                table_address, entry_offset);
      continue;
    }

    if (table_info.signature == "DSDT") {
      if (dsdt_seen) {
        add_error(report, FindingCode::DuplicateDsdt,
                  "XSDT contains more than one DSDT", table_info.signature,
                  table_address, entry_offset);
      }
      dsdt_seen = true;
    }

    if (table_info.signature == "DSDT" ||
        table_info.signature == "SSDT") {
      AmlParser parser(table, table_info, policy, report);
      parser.parse();
      report.tables.back().aml_parsed = true;
    }
  }
}

}  // namespace

const char* to_string(FindingCode code) noexcept {
  switch (code) {
    case FindingCode::InvalidRsdpMagic:
      return "InvalidRsdpMagic";
    case FindingCode::RsdpTooSmall:
      return "RsdpTooSmall";
    case FindingCode::InvalidRsdpChecksum:
      return "InvalidRsdpChecksum";
    case FindingCode::InvalidRsdpLength:
      return "InvalidRsdpLength";
    case FindingCode::UnsupportedRsdpRevision:
      return "UnsupportedRsdpRevision";
    case FindingCode::InvalidRsdpXsdtAddress:
      return "InvalidRsdpXsdtAddress";
    case FindingCode::InvalidXsdtSignature:
      return "InvalidXsdtSignature";
    case FindingCode::InvalidXsdtLength:
      return "InvalidXsdtLength";
    case FindingCode::InvalidXsdtEntryAlignment:
      return "InvalidXsdtEntryAlignment";
    case FindingCode::TooManyXsdtEntries:
      return "TooManyXsdtEntries";
    case FindingCode::InvalidTableSignature:
      return "InvalidTableSignature";
    case FindingCode::InvalidTableLength:
      return "InvalidTableLength";
    case FindingCode::InvalidTableChecksum:
      return "InvalidTableChecksum";
    case FindingCode::TableReadFailure:
      return "TableReadFailure";
    case FindingCode::DuplicateDsdt:
      return "DuplicateDsdt";
    case FindingCode::PkgLengthTruncated:
      return "PkgLengthTruncated";
    case FindingCode::PkgLengthReservedBits:
      return "PkgLengthReservedBits";
    case FindingCode::PkgLengthOutOfBounds:
      return "PkgLengthOutOfBounds";
    case FindingCode::InvalidNamePath:
      return "InvalidNamePath";
    case FindingCode::InvalidContainer:
      return "InvalidContainer";
    case FindingCode::NestingTooDeep:
      return "NestingTooDeep";
    case FindingCode::NonConstantRegionOperand:
      return "NonConstantRegionOperand";
    case FindingCode::InvalidOperationRegion:
      return "InvalidOperationRegion";
    case FindingCode::SystemMemoryWrap:
      return "SystemMemoryWrap";
    case FindingCode::SystemMemoryOverlap:
      return "SystemMemoryOverlap";
    case FindingCode::SystemIoOutOfRange:
      return "SystemIoOutOfRange";
    case FindingCode::SystemIoRestricted:
      return "SystemIoRestricted";
    case FindingCode::UnauthorizedDynamicLoad:
      return "UnauthorizedDynamicLoad";
    case FindingCode::InvalidPolicyRange:
      return "InvalidPolicyRange";
  }
  return "Unknown";
}

const char* to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::Warning:
      return "Warning";
    case Severity::Error:
      return "Error";
  }
  return "Unknown";
}

PkgLengthResult decode_pkg_length(const std::uint8_t* data,
                                  std::size_t size) noexcept {
  return decode_pkg_length(data, size, 0U);
}

PkgLengthResult decode_pkg_length(const std::uint8_t* data, std::size_t size,
                                  std::size_t offset) noexcept {
  PkgLengthResult result;
  if (data == nullptr || offset >= size) {
    return result;
  }

  const std::uint8_t lead = data[offset];
  const std::uint8_t follow_count =
      static_cast<std::uint8_t>(lead >> 6U);
  if (follow_count == 0U) {
    result.status = PkgLengthStatus::Ok;
    result.value = static_cast<std::uint32_t>(lead & 0x3FU);
    result.encoded_bytes = 1U;
    return result;
  }

  if ((lead & 0x30U) != 0U) {
    result.status = PkgLengthStatus::ReservedBitsSet;
    return result;
  }
  if (size - offset <= static_cast<std::size_t>(follow_count)) {
    return result;
  }

  std::uint32_t value = static_cast<std::uint32_t>(lead & 0x0FU);
  for (std::uint8_t index = 1U; index <= follow_count; ++index) {
    const std::uint32_t shift =
        8U * static_cast<std::uint32_t>(index) - 4U;
    value |= static_cast<std::uint32_t>(data[offset + index]) << shift;
  }
  result.status = PkgLengthStatus::Ok;
  result.value = value;
  result.encoded_bytes = static_cast<std::uint8_t>(follow_count + 1U);
  return result;
}

bool AuditReport::safe() const noexcept {
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Error) {
      return false;
    }
  }
  return true;
}

bool AuditReport::valid() const noexcept { return safe(); }

AuditPolicy AuditPolicy::host_baseline() {
  AuditPolicy policy;
  policy.protected_physical_ranges.push_back(
      AddressRange{"firmware-low-memory", 0U, 0x00100000U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"legacy-dma-1", 0x0000U, 0x0020U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"pic-1", 0x0020U, 0x0002U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"pit", 0x0040U, 0x0004U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"keyboard-controller", 0x0060U, 0x0005U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"cmos-rtc", 0x0070U, 0x0008U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"post-diagnostic", 0x0080U, 0x0001U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"a20-gate", 0x0092U, 0x0001U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"pic-2", 0x00A0U, 0x0002U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"legacy-dma-2", 0x00C0U, 0x0020U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"fpu", 0x00F0U, 0x0001U});
  policy.denied_io_port_ranges.push_back(
      AddressRange{"pci-config", 0x0CF8U, 0x0008U});
  return policy;
}

AuditReport audit_firmware(const void* rsdp, std::size_t rsdp_length,
                           const MemoryReader& reader,
                           const AuditPolicy& policy) {
  AuditReport report;
  if (rsdp == nullptr || rsdp_length < kRsdpV2Size) {
    add_error(report, FindingCode::RsdpTooSmall,
              "RSDP v2 image is smaller than 36 bytes", "RSDP", 0U, 0U);
    return report;
  }

  const auto* bytes = static_cast<const std::uint8_t*>(rsdp);
  if (std::memcmp(bytes, "RSD PTR ", 8U) != 0) {
    add_error(report, FindingCode::InvalidRsdpMagic,
              "RSDP magic is not \"RSD PTR \"", "RSDP", 0U, 0U);
    return report;
  }
  if (!checksum_is_zero(bytes, 20U)) {
    add_error(report, FindingCode::InvalidRsdpChecksum,
              "RSDP first-20-byte checksum does not sum to zero", "RSDP", 0U,
              0U);
  }
  if (!checksum_is_zero(bytes, kRsdpV2Size)) {
    add_error(report, FindingCode::InvalidRsdpChecksum,
              "RSDP full-36-byte checksum does not sum to zero", "RSDP", 0U,
              0U);
  }
  if (bytes[15U] < 2U) {
    add_error(report, FindingCode::UnsupportedRsdpRevision,
              "RSDP revision is older than ACPI 2.0", "RSDP", 0U, 0U);
    return report;
  }

  const std::uint32_t declared_length = read_le32(bytes + 20U);
  if (declared_length < kRsdpV2Size) {
    add_error(report, FindingCode::InvalidRsdpLength,
              "RSDP length field is smaller than 36 bytes", "RSDP", 0U, 0U);
  }

  const std::uint64_t xsdt_address = read_le64(bytes + 24U);
  if (xsdt_address == 0U) {
    add_error(report, FindingCode::InvalidRsdpXsdtAddress,
              "RSDP XsdtAddress is zero", "RSDP", 0U, 0U);
    return report;
  }

  audit_xsdt(xsdt_address, reader, policy, report);
  return report;
}

AuditReport audit_firmware(const std::vector<std::uint8_t>& rsdp,
                           const MemoryReader& reader,
                           const AuditPolicy& policy) {
  return audit_firmware(rsdp.data(), rsdp.size(), reader, policy);
}

AuditReport audit_firmware_at(std::uint64_t rsdp_address,
                              const MemoryReader& reader,
                              const AuditPolicy& policy) {
  std::vector<std::uint8_t> rsdp;
  if (!read_exact(reader, rsdp_address, kRsdpV2Size, rsdp)) {
    AuditReport report;
    add_error(report, FindingCode::TableReadFailure,
              "failed to read the RSDP", "RSDP", rsdp_address);
    return report;
  }
  return audit_firmware(rsdp.data(), rsdp.size(), reader, policy);
}

}  // namespace acpi_audit
