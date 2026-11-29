#include "android_boot_audit/audit.h"

#include <algorithm>
#include <limits>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace android_boot_audit {
namespace {

constexpr std::uint32_t kMaxBootSignatureSize = 4096U;

bool range_fits(std::uint64_t offset, std::uint64_t length,
                std::uint64_t total) noexcept {
  return offset <= total && length <= total - offset;
}

bool checked_add(std::uint64_t lhs, std::uint64_t rhs,
                 std::uint64_t& result) noexcept {
  if (lhs > std::numeric_limits<std::uint64_t>::max() - rhs) {
    return false;
  }
  result = lhs + rhs;
  return true;
}

bool checked_align_up(std::uint64_t value, std::uint64_t alignment,
                      std::uint64_t& result) noexcept {
  if (alignment == 0U) {
    return false;
  }
  const std::uint64_t remainder = value % alignment;
  if (remainder == 0U) {
    result = value;
    return true;
  }
  return checked_add(value, alignment - remainder, result);
}

bool read_u32(const std::uint8_t* data, std::uint64_t total,
              std::uint64_t offset, std::uint32_t& value) noexcept {
  if (data == nullptr || !range_fits(offset, 4U, total)) {
    return false;
  }
  const std::size_t index = static_cast<std::size_t>(offset);
  value = static_cast<std::uint32_t>(data[index]) |
          (static_cast<std::uint32_t>(data[index + 1U]) << 8U) |
          (static_cast<std::uint32_t>(data[index + 2U]) << 16U) |
          (static_cast<std::uint32_t>(data[index + 3U]) << 24U);
  return true;
}

bool read_u64(const std::uint8_t* data, std::uint64_t total,
              std::uint64_t offset, std::uint64_t& value) noexcept {
  std::uint32_t low = 0U;
  std::uint32_t high = 0U;
  if (!range_fits(offset, 8U, total)) {
    return false;
  }
  if (!read_u32(data, total, offset, low) ||
      !read_u32(data, total, offset + 4U, high)) {
    return false;
  }
  value = static_cast<std::uint64_t>(low) |
          (static_cast<std::uint64_t>(high) << 32U);
  return true;
}

bool matches_bytes(const std::uint8_t* data, std::uint64_t total,
                   std::uint64_t offset, std::string_view expected) noexcept {
  if (data == nullptr || !range_fits(offset, expected.size(), total)) {
    return false;
  }
  const std::size_t base = static_cast<std::size_t>(offset);
  for (std::size_t index = 0U; index < expected.size(); ++index) {
    const auto actual = static_cast<char>(data[base + index]);
    if (actual != expected[index]) {
      return false;
    }
  }
  return true;
}

void add_issue(AuditReport& report, AuditErrorCode code, std::uint64_t offset,
               std::string message) {
  report.issues.push_back(AuditIssue{code, offset, std::move(message)});
}

bool is_control_character(std::uint8_t value) noexcept {
  return value < 0x20U || value == 0x7fU;
}

std::string lower_ascii(std::string_view value) {
  std::string lowered;
  lowered.reserve(value.size());
  for (const char character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (byte >= static_cast<unsigned char>('A') &&
        byte <= static_cast<unsigned char>('Z')) {
      lowered.push_back(static_cast<char>(byte - static_cast<unsigned char>('A') +
                                          static_cast<unsigned char>('a')));
    } else {
      lowered.push_back(character);
    }
  }
  return lowered;
}

std::string_view trim_ascii_space(std::string_view value) noexcept {
  std::size_t begin = 0U;
  std::size_t end = value.size();
  while (begin < end &&
         (value[begin] == ' ' || value[begin] == '\t')) {
    ++begin;
  }
  while (end > begin &&
         (value[end - 1U] == ' ' || value[end - 1U] == '\t')) {
    --end;
  }
  return value.substr(begin, end - begin);
}

std::string forbidden_parameter_reason(std::string_view key,
                                       std::string_view value) {
  const std::string lowered_key = lower_ascii(trim_ascii_space(key));
  const std::string lowered_value = lower_ascii(trim_ascii_space(value));

  bool forbidden = false;
  if (lowered_key == "nokaslr") {
    forbidden = true;
  } else if (lowered_key == "init" || lowered_key == "androidboot.init") {
    forbidden = true;
  } else if (lowered_key == "enforcing" ||
             lowered_key == "androidboot.enforcing") {
    forbidden = lowered_value == "0" || lowered_value == "false" ||
                lowered_value == "no";
  } else if (lowered_key == "selinux" ||
             lowered_key == "androidboot.selinux") {
    forbidden = lowered_value == "0" || lowered_value == "disabled" ||
                lowered_value == "permissive";
  } else if (lowered_key == "androidboot.veritymode") {
    forbidden = lowered_value == "disabled" || lowered_value == "logging" ||
                lowered_value == "off";
  }

  if (!forbidden) {
    return {};
  }

  std::string reason = "forbidden boot parameter: ";
  reason += lowered_key;
  if (!lowered_value.empty()) {
    reason.push_back('=');
    reason += lowered_value;
  }
  return reason;
}

void inspect_cmdline_tokens(std::string_view cmdline,
                            std::uint64_t base_offset, AuditReport& report) {
  std::size_t token_start = 0U;
  while (token_start < cmdline.size()) {
    while (token_start < cmdline.size() && cmdline[token_start] == ' ') {
      ++token_start;
    }
    if (token_start == cmdline.size()) {
      break;
    }

    std::size_t token_end = cmdline.find(' ', token_start);
    if (token_end == std::string_view::npos) {
      token_end = cmdline.size();
    }
    const std::string_view token =
        cmdline.substr(token_start, token_end - token_start);
    const std::size_t equals = token.find('=');
    const std::string_view key = equals == std::string_view::npos
                                     ? token
                                     : token.substr(0U, equals);
    const std::string_view value = equals == std::string_view::npos
                                       ? std::string_view{}
                                       : token.substr(equals + 1U);

    std::string reason = forbidden_parameter_reason(key, value);
    if (!reason.empty()) {
      add_issue(report, AuditErrorCode::ForbiddenBootParameter,
                base_offset + static_cast<std::uint64_t>(token_start),
                std::move(reason));
    }
    token_start = token_end;
  }
}

void inspect_cmdline_field(const std::uint8_t* data, std::uint64_t total,
                           std::uint64_t offset, std::size_t field_size,
                           std::string& output, AuditReport& report) {
  if (!range_fits(offset, field_size, total)) {
    add_issue(report, AuditErrorCode::Truncated, offset,
              "cmdline field is outside the image");
    return;
  }

  const std::size_t base = static_cast<std::size_t>(offset);
  std::size_t length = field_size;
  bool terminated = false;
  for (std::size_t index = 0U; index < field_size; ++index) {
    if (data[base + index] == 0U) {
      length = index;
      terminated = true;
      break;
    }
  }

  if (!terminated) {
    add_issue(report, AuditErrorCode::CmdlineNotTerminated,
              offset + static_cast<std::uint64_t>(field_size),
              "fixed-size cmdline is not NUL terminated");
    return;
  }

  for (std::size_t index = length + 1U; index < field_size; ++index) {
    if (data[base + index] != 0U) {
      add_issue(report, AuditErrorCode::CmdlineTrailingData,
                offset + static_cast<std::uint64_t>(index),
                "non-zero data follows the cmdline terminator");
      break;
    }
  }

  bool has_control = false;
  for (std::size_t index = 0U; index < length; ++index) {
    if (is_control_character(data[base + index])) {
      add_issue(report, AuditErrorCode::ControlCharacter,
                offset + static_cast<std::uint64_t>(index),
                "cmdline contains an illegal control character");
      has_control = true;
      break;
    }
  }

  output.assign(reinterpret_cast<const char*>(data + base), length);
  if (!has_control) {
    inspect_cmdline_tokens(std::string_view(output), offset, report);
  }
}

void inspect_zero_padding(const std::uint8_t* data, std::uint64_t total,
                          std::uint64_t begin, std::uint64_t end,
                          std::string_view section, AuditReport& report) {
  if (begin >= end) {
    return;
  }
  if (!range_fits(begin, end - begin, total)) {
    add_issue(report, AuditErrorCode::SectionOutOfBounds, begin,
              std::string(section) + " padding is outside the image");
    return;
  }
  const std::size_t base = static_cast<std::size_t>(begin);
  const std::size_t count = static_cast<std::size_t>(end - begin);
  for (std::size_t index = 0U; index < count; ++index) {
    if (data[base + index] != 0U) {
      add_issue(report, AuditErrorCode::NonZeroPadding,
                begin + static_cast<std::uint64_t>(index),
                std::string(section) + " alignment padding is non-zero");
      return;
    }
  }
}

void inspect_trailing_data(const std::uint8_t* data, std::uint64_t declared,
                           std::uint64_t actual, AuditReport& report) {
  if (actual <= declared) {
    return;
  }
  const std::size_t base = static_cast<std::size_t>(declared);
  const std::size_t count = static_cast<std::size_t>(actual - declared);
  for (std::size_t index = 0U; index < count; ++index) {
    if (data[base + index] != 0U) {
      add_issue(report, AuditErrorCode::HiddenTrailingData,
                declared + static_cast<std::uint64_t>(index),
                "non-zero hidden data exists after the declared image size");
      return;
    }
  }
}

bool extract_entry_name(const std::uint8_t* data, std::uint64_t total,
                        std::uint64_t offset, std::string& output,
                        AuditReport& report) {
  constexpr std::size_t kNameFieldSize = kRamdiskNameSize;
  if (!range_fits(offset, kNameFieldSize, total)) {
    add_issue(report, AuditErrorCode::RamdiskEntryInvalidName, offset,
              "ramdisk name field is outside the table");
    return false;
  }

  const std::size_t base = static_cast<std::size_t>(offset);
  std::size_t length = kNameFieldSize;
  bool terminated = false;
  for (std::size_t index = 0U; index < kNameFieldSize; ++index) {
    if (data[base + index] == 0U) {
      length = index;
      terminated = true;
      break;
    }
  }

  bool valid = true;
  if (!terminated) {
    add_issue(report, AuditErrorCode::RamdiskEntryInvalidName, offset,
              "ramdisk name is not NUL terminated");
    valid = false;
  }
  if (length == 0U) {
    add_issue(report, AuditErrorCode::RamdiskEntryInvalidName, offset,
              "ramdisk name is empty");
    valid = false;
  }
  for (std::size_t index = 0U; index < length; ++index) {
    if (is_control_character(data[base + index])) {
      add_issue(report, AuditErrorCode::RamdiskEntryInvalidName,
                offset + static_cast<std::uint64_t>(index),
                "ramdisk name contains a control character");
      valid = false;
      break;
    }
  }
  if (terminated) {
    for (std::size_t index = length + 1U; index < kNameFieldSize; ++index) {
      if (data[base + index] != 0U) {
        add_issue(report, AuditErrorCode::RamdiskEntryInvalidName,
                  offset + static_cast<std::uint64_t>(index),
                  "non-zero data follows the ramdisk name terminator");
        valid = false;
        break;
      }
    }
  }

  output.assign(reinterpret_cast<const char*>(data + base), length);
  return valid;
}

void inspect_bootconfig(const std::uint8_t* data, std::uint64_t total,
                        ByteRange range, AuditReport& report) {
  if (range.size == 0U) {
    return;
  }
  if (!range_fits(range.offset, range.size, total)) {
    add_issue(report, AuditErrorCode::SectionOutOfBounds, range.offset,
              "bootconfig section is outside the image");
    return;
  }
  if (range.size < kBootconfigTrailerSize) {
    add_issue(report, AuditErrorCode::InvalidBootconfigTrailer, range.offset,
              "bootconfig section is smaller than its trailer");
    return;
  }

  const std::uint64_t payload_size = range.size - kBootconfigTrailerSize;
  const std::uint64_t trailer_offset = range.offset + payload_size;
  const std::uint64_t magic_field_offset =
      trailer_offset +
      static_cast<std::uint64_t>(kBootconfigTrailerSize -
                                 kBootconfigMagicSize);

  static constexpr std::string_view kBootconfigMagic = "#BOOTCONFIG\n";
  if (!matches_bytes(data, total, magic_field_offset, kBootconfigMagic)) {
    add_issue(report, AuditErrorCode::InvalidBootconfigTrailer,
              magic_field_offset,
              "bootconfig trailer magic is not \"#BOOTCONFIG\\n\"");
    return;
  }

  std::uint32_t stored_checksum = 0U;
  std::uint32_t stored_size = 0U;
  if (!read_u32(data, total, trailer_offset, stored_checksum) ||
      !read_u32(data, total, trailer_offset + 4U, stored_size)) {
    add_issue(report, AuditErrorCode::InvalidBootconfigTrailer, trailer_offset,
              "bootconfig trailer is truncated");
    return;
  }

  if (static_cast<std::uint64_t>(stored_size) != payload_size) {
    add_issue(report, AuditErrorCode::BootconfigLengthMismatch,
              trailer_offset + 4U,
              "bootconfig trailer length does not match the payload");
    return;
  }

  std::uint32_t checksum = 0U;
  const std::size_t base = static_cast<std::size_t>(range.offset);
  const std::size_t payload_length = static_cast<std::size_t>(payload_size);
  for (std::size_t index = 0U; index < payload_length; ++index) {
    checksum += static_cast<std::uint32_t>(data[base + index]);
  }
  if (checksum != stored_checksum) {
    add_issue(report, AuditErrorCode::BootconfigChecksumMismatch,
              trailer_offset,
              "bootconfig payload checksum does not match its trailer");
    return;
  }

  const std::string_view payload(
      reinterpret_cast<const char*>(data + base), payload_length);
  for (std::size_t index = 0U; index < payload.size(); ++index) {
    const auto byte = static_cast<std::uint8_t>(payload[index]);
    if (byte != static_cast<std::uint8_t>('\n') &&
        byte != static_cast<std::uint8_t>('\t') &&
        is_control_character(byte)) {
      add_issue(report, AuditErrorCode::ControlCharacter,
                range.offset + static_cast<std::uint64_t>(index),
                "bootconfig contains an illegal control character");
      return;
    }
  }

  std::size_t line_start = 0U;
  while (line_start < payload.size()) {
    std::size_t line_end = payload.find('\n', line_start);
    if (line_end == std::string_view::npos) {
      line_end = payload.size();
    }
    const std::string_view line =
        trim_ascii_space(payload.substr(line_start, line_end - line_start));
    if (!line.empty() && line.front() != '#') {
      const std::size_t equals = line.find('=');
      const std::string_view key =
          equals == std::string_view::npos ? line : line.substr(0U, equals);
      const std::string_view value =
          equals == std::string_view::npos
              ? std::string_view{}
              : line.substr(equals + 1U);
      std::string reason = forbidden_parameter_reason(key, value);
      if (!reason.empty()) {
        add_issue(report, AuditErrorCode::ForbiddenBootParameter,
                  range.offset + static_cast<std::uint64_t>(line_start),
                  std::move(reason));
      }
    }
    line_start = line_end + 1U;
  }
}

void inspect_boot_image_os_version(const BootImageInfo& image,
                                   const AuditPolicy& policy,
                                   AuditReport& report) {
  if (image.os.security_patch_month == 0U ||
      image.os.security_patch_month > 12U) {
    add_issue(report, AuditErrorCode::InvalidOsVersion, 16U,
              "os_version contains a security patch month outside 1..12");
  }

  const OsVersionBaseline& baseline = policy.minimum_os_version;
  const auto current_version =
      std::make_tuple(image.os.major, image.os.minor, image.os.patch);
  const auto minimum_version =
      std::make_tuple(baseline.major, baseline.minor, baseline.patch);
  if (current_version < minimum_version) {
    add_issue(report, AuditErrorCode::SecurityPatchRollback, 16U,
              "kernel version is below the anti-rollback baseline");
  }

  const auto current_patch =
      std::make_tuple(image.os.security_patch_year,
                      image.os.security_patch_month);
  const auto minimum_patch =
      std::make_tuple(baseline.security_patch_year,
                      baseline.security_patch_month);
  if (current_patch < minimum_patch) {
    add_issue(report, AuditErrorCode::SecurityPatchRollback, 16U,
              "security patch level is below the anti-rollback baseline");
  }
}

}  // namespace

const char* to_string(AuditErrorCode code) noexcept {
  switch (code) {
    case AuditErrorCode::None:
      return "None";
    case AuditErrorCode::NullInput:
      return "NullInput";
    case AuditErrorCode::Truncated:
      return "Truncated";
    case AuditErrorCode::BadBootMagic:
      return "BadBootMagic";
    case AuditErrorCode::BadVendorBootMagic:
      return "BadVendorBootMagic";
    case AuditErrorCode::UnsupportedBootHeaderVersion:
      return "UnsupportedBootHeaderVersion";
    case AuditErrorCode::UnsupportedVendorHeaderVersion:
      return "UnsupportedVendorHeaderVersion";
    case AuditErrorCode::InvalidBootHeaderSize:
      return "InvalidBootHeaderSize";
    case AuditErrorCode::InvalidVendorHeaderSize:
      return "InvalidVendorHeaderSize";
    case AuditErrorCode::InvalidPageSize:
      return "InvalidPageSize";
    case AuditErrorCode::InvalidSignatureSize:
      return "InvalidSignatureSize";
    case AuditErrorCode::InvalidOsVersion:
      return "InvalidOsVersion";
    case AuditErrorCode::SecurityPatchRollback:
      return "SecurityPatchRollback";
    case AuditErrorCode::CmdlineNotTerminated:
      return "CmdlineNotTerminated";
    case AuditErrorCode::CmdlineTrailingData:
      return "CmdlineTrailingData";
    case AuditErrorCode::ForbiddenBootParameter:
      return "ForbiddenBootParameter";
    case AuditErrorCode::ControlCharacter:
      return "ControlCharacter";
    case AuditErrorCode::InvalidBootconfigTrailer:
      return "InvalidBootconfigTrailer";
    case AuditErrorCode::BootconfigLengthMismatch:
      return "BootconfigLengthMismatch";
    case AuditErrorCode::BootconfigChecksumMismatch:
      return "BootconfigChecksumMismatch";
    case AuditErrorCode::RamdiskTableBounds:
      return "RamdiskTableBounds";
    case AuditErrorCode::RamdiskTableSizeMismatch:
      return "RamdiskTableSizeMismatch";
    case AuditErrorCode::RamdiskTableEntryOutOfRange:
      return "RamdiskTableEntryOutOfRange";
    case AuditErrorCode::RamdiskTableOverlap:
      return "RamdiskTableOverlap";
    case AuditErrorCode::RamdiskTableDuplicateName:
      return "RamdiskTableDuplicateName";
    case AuditErrorCode::RamdiskEntryInvalidType:
      return "RamdiskEntryInvalidType";
    case AuditErrorCode::RamdiskEntryInvalidName:
      return "RamdiskEntryInvalidName";
    case AuditErrorCode::InvalidDtbAddress:
      return "InvalidDtbAddress";
    case AuditErrorCode::SectionOverflow:
      return "SectionOverflow";
    case AuditErrorCode::SectionOutOfBounds:
      return "SectionOutOfBounds";
    case AuditErrorCode::NonZeroPadding:
      return "NonZeroPadding";
    case AuditErrorCode::HiddenTrailingData:
      return "HiddenTrailingData";
  }
  return "Unknown";
}

bool AuditReport::has(AuditErrorCode code) const noexcept {
  return std::any_of(issues.begin(), issues.end(),
                     [code](const AuditIssue& issue) {
                       return issue.code == code;
                     });
}

ImageAuditor::ImageAuditor(AuditPolicy policy) noexcept : policy_(policy) {}

BootImageAuditResult ImageAuditor::AuditBootImage(
    const std::uint8_t* data, std::size_t size) const {
  BootImageAuditResult result;
  result.image.actual_size = static_cast<std::uint64_t>(size);

  if (data == nullptr) {
    add_issue(result.report, AuditErrorCode::NullInput, 0U,
              "boot image input is null");
    return result;
  }

  const std::uint64_t total = static_cast<std::uint64_t>(size);
  static constexpr std::string_view kBootMagic = "ANDROID!";
  if (!matches_bytes(data, total, 0U, kBootMagic)) {
    add_issue(result.report, AuditErrorCode::BadBootMagic, 0U,
              "boot image magic is not \"ANDROID!\"");
    return result;
  }

  std::uint32_t header_version = 0U;
  if (!read_u32(data, total, 40U, header_version)) {
    add_issue(result.report, AuditErrorCode::Truncated, 40U,
              "boot header version is truncated");
    return result;
  }
  result.image.header_version = header_version;
  if (header_version != 3U && header_version != 4U) {
    add_issue(result.report, AuditErrorCode::UnsupportedBootHeaderVersion, 40U,
              "boot image header_version must be 3 or 4");
    return result;
  }

  std::uint32_t kernel_size = 0U;
  std::uint32_t ramdisk_size = 0U;
  std::uint32_t os_version = 0U;
  std::uint32_t header_size = 0U;
  if (!read_u32(data, total, 8U, kernel_size) ||
      !read_u32(data, total, 12U, ramdisk_size) ||
      !read_u32(data, total, 16U, os_version) ||
      !read_u32(data, total, 20U, header_size)) {
    add_issue(result.report, AuditErrorCode::Truncated, 8U,
              "boot header fields are truncated");
    return result;
  }

  result.image.kernel_size = kernel_size;
  result.image.ramdisk_size = ramdisk_size;
  result.image.os_version = os_version;
  result.image.header_size = header_size;

  const std::uint32_t expected_header_size =
      header_version == 3U ? kBootHeaderSizeV3 : kBootHeaderSizeV4;
  if (header_size != expected_header_size ||
      header_size > kBootImagePageSize) {
    add_issue(result.report, AuditErrorCode::InvalidBootHeaderSize, 20U,
              "boot header_size does not match the declared version");
  }

  std::uint32_t signature_size = 0U;
  if (header_version == 4U &&
      !read_u32(data, total, 1580U, signature_size)) {
    add_issue(result.report, AuditErrorCode::Truncated, 1580U,
              "boot signature_size is truncated");
    return result;
  }
  result.image.signature_size = signature_size;
  if (header_version == 4U && signature_size > kMaxBootSignatureSize) {
    add_issue(result.report, AuditErrorCode::InvalidSignatureSize, 1580U,
              "boot signature_size exceeds 4096 bytes");
  }

  result.image.os.major = (os_version >> 25U) & 0x7fU;
  result.image.os.minor = (os_version >> 18U) & 0x7fU;
  result.image.os.patch = (os_version >> 11U) & 0x7fU;
  result.image.os.security_patch_year =
      ((os_version >> 4U) & 0x7fU) + 2000U;
  result.image.os.security_patch_month = os_version & 0x0fU;
  inspect_boot_image_os_version(result.image, policy_, result.report);

  inspect_cmdline_field(data, total, 44U, kBootCmdlineSize,
                        result.image.cmdline, result.report);

  std::uint64_t kernel_allocation = 0U;
  std::uint64_t ramdisk_allocation = 0U;
  std::uint64_t signature_allocation = 0U;
  std::uint64_t kernel_offset = kBootImagePageSize;
  std::uint64_t ramdisk_offset = 0U;
  std::uint64_t signature_offset = 0U;
  std::uint64_t declared_size = 0U;
  bool layout_valid = true;

  if (!checked_align_up(kernel_size, kBootImagePageSize, kernel_allocation) ||
      !checked_add(kernel_offset, kernel_allocation, ramdisk_offset) ||
      !checked_align_up(ramdisk_size, kBootImagePageSize,
                        ramdisk_allocation) ||
      !checked_add(ramdisk_offset, ramdisk_allocation, signature_offset) ||
      !checked_align_up(signature_size, kBootImagePageSize,
                        signature_allocation) ||
      !checked_add(signature_offset, signature_allocation, declared_size)) {
    add_issue(result.report, AuditErrorCode::SectionOverflow, 0U,
              "boot image section layout overflows 64-bit arithmetic");
    layout_valid = false;
  }

  result.image.header = ByteRange{0U, kBootImagePageSize};
  result.image.kernel =
      ByteRange{kernel_offset, static_cast<std::uint64_t>(kernel_size)};
  result.image.ramdisk =
      ByteRange{ramdisk_offset, static_cast<std::uint64_t>(ramdisk_size)};
  result.image.signature =
      ByteRange{signature_offset, static_cast<std::uint64_t>(signature_size)};
  result.image.declared_size = declared_size;

  if (!layout_valid) {
    return result;
  }

  if (declared_size > total) {
    add_issue(result.report, AuditErrorCode::SectionOutOfBounds, total,
              "declared boot image sections exceed the supplied image");
    return result;
  }

  const std::uint64_t header_padding_end = kBootImagePageSize;
  if (header_size <= header_padding_end) {
    inspect_zero_padding(data, total,
                         static_cast<std::uint64_t>(header_size),
                         header_padding_end, "boot header", result.report);
  }
  inspect_zero_padding(data, total,
                       kernel_offset + static_cast<std::uint64_t>(kernel_size),
                       kernel_offset + kernel_allocation, "kernel",
                       result.report);
  inspect_zero_padding(
      data, total, ramdisk_offset + static_cast<std::uint64_t>(ramdisk_size),
      ramdisk_offset + ramdisk_allocation, "ramdisk", result.report);
  if (header_version == 4U) {
    inspect_zero_padding(
        data, total,
        signature_offset + static_cast<std::uint64_t>(signature_size),
        signature_offset + signature_allocation, "boot signature",
        result.report);
  }
  inspect_trailing_data(data, declared_size, total, result.report);
  return result;
}

BootImageAuditResult ImageAuditor::AuditBootImage(
    const std::vector<std::uint8_t>& data) const {
  return AuditBootImage(data.data(), data.size());
}

VendorBootImageAuditResult ImageAuditor::AuditVendorBootImage(
    const std::uint8_t* data, std::size_t size) const {
  VendorBootImageAuditResult result;
  result.image.actual_size = static_cast<std::uint64_t>(size);

  if (data == nullptr) {
    add_issue(result.report, AuditErrorCode::NullInput, 0U,
              "vendor_boot image input is null");
    return result;
  }

  const std::uint64_t total = static_cast<std::uint64_t>(size);
  static constexpr std::string_view kVendorMagic = "VNDRBOOT";
  if (!matches_bytes(data, total, 0U, kVendorMagic)) {
    add_issue(result.report, AuditErrorCode::BadVendorBootMagic, 0U,
              "vendor_boot image magic is not \"VNDRBOOT\"");
    return result;
  }

  std::uint32_t header_version = 0U;
  std::uint32_t page_size = 0U;
  if (!read_u32(data, total, 8U, header_version) ||
      !read_u32(data, total, 12U, page_size)) {
    add_issue(result.report, AuditErrorCode::Truncated, 8U,
              "vendor_boot header version or page_size is truncated");
    return result;
  }
  result.image.header_version = header_version;
  result.image.page_size = page_size;
  if (header_version != 3U && header_version != 4U) {
    add_issue(result.report, AuditErrorCode::UnsupportedVendorHeaderVersion,
              8U, "vendor_boot header_version must be 3 or 4");
    return result;
  }

  const bool page_size_is_power_of_two =
      page_size >= 2048U && page_size <= 65536U &&
      (page_size & (page_size - 1U)) == 0U;
  if (!page_size_is_power_of_two) {
    add_issue(result.report, AuditErrorCode::InvalidPageSize, 12U,
              "vendor_boot page_size must be a power of two in 2048..65536");
    return result;
  }

  std::uint32_t kernel_addr = 0U;
  std::uint32_t ramdisk_addr = 0U;
  std::uint32_t vendor_ramdisk_size = 0U;
  std::uint32_t tags_addr = 0U;
  std::uint32_t header_size = 0U;
  std::uint32_t dtb_size = 0U;
  std::uint64_t dtb_addr = 0U;
  if (!read_u32(data, total, 16U, kernel_addr) ||
      !read_u32(data, total, 20U, ramdisk_addr) ||
      !read_u32(data, total, 24U, vendor_ramdisk_size) ||
      !read_u32(data, total, 2076U, tags_addr) ||
      !read_u32(data, total, 2096U, header_size) ||
      !read_u32(data, total, 2100U, dtb_size) ||
      !read_u64(data, total, 2104U, dtb_addr)) {
    add_issue(result.report, AuditErrorCode::Truncated, 16U,
              "vendor_boot header fields are truncated");
    return result;
  }

  result.image.kernel_addr = kernel_addr;
  result.image.ramdisk_addr = ramdisk_addr;
  result.image.vendor_ramdisk_size = vendor_ramdisk_size;
  result.image.tags_addr = tags_addr;
  result.image.header_size = header_size;
  result.image.dtb_size = dtb_size;
  result.image.dtb_addr = dtb_addr;

  const std::uint32_t expected_header_size =
      header_version == 3U ? kVendorBootHeaderSizeV3
                           : kVendorBootHeaderSizeV4;
  if (header_size != expected_header_size) {
    add_issue(result.report, AuditErrorCode::InvalidVendorHeaderSize, 2096U,
              "vendor_boot header_size does not match the declared version");
  }
  if (header_size > page_size) {
    add_issue(result.report, AuditErrorCode::InvalidVendorHeaderSize, 2096U,
              "vendor_boot header_size exceeds page_size");
  }

  if (dtb_size > 0U && dtb_addr == 0U) {
    add_issue(result.report, AuditErrorCode::InvalidDtbAddress, 2104U,
              "non-empty DTB has a zero dtb_addr");
  }

  inspect_cmdline_field(data, total, 28U, kVendorBootCmdlineSize,
                        result.image.cmdline, result.report);

  const std::uint64_t name_offset = 2080U;
  if (range_fits(name_offset, 16U, total)) {
    const std::size_t name_base = static_cast<std::size_t>(name_offset);
    std::size_t name_length = 16U;
    for (std::size_t index = 0U; index < 16U; ++index) {
      if (data[name_base + index] == 0U) {
        name_length = index;
        break;
      }
    }
    result.image.name.assign(
        reinterpret_cast<const char*>(data + name_base), name_length);
  }

  std::uint32_t table_size = 0U;
  std::uint32_t entry_num = 0U;
  std::uint32_t entry_size = 0U;
  std::uint32_t bootconfig_size = 0U;
  if (header_version == 4U) {
    if (!read_u32(data, total, 2112U, table_size) ||
        !read_u32(data, total, 2116U, entry_num) ||
        !read_u32(data, total, 2120U, entry_size) ||
        !read_u32(data, total, 2124U, bootconfig_size)) {
      add_issue(result.report, AuditErrorCode::Truncated, 2112U,
                "vendor_boot v4 extended header is truncated");
      return result;
    }
    result.image.vendor_ramdisk_table_size = table_size;
    result.image.vendor_ramdisk_table_entry_num = entry_num;
    result.image.vendor_ramdisk_table_entry_size = entry_size;
    result.image.bootconfig_size = bootconfig_size;

    if (entry_size < kVendorRamdiskTableEntrySizeMin) {
      add_issue(result.report, AuditErrorCode::RamdiskTableBounds, 2120U,
                "vendor_ramdisk_table entry_size is smaller than 108");
    }
    const std::uint64_t required_table_size =
        static_cast<std::uint64_t>(entry_num) *
        static_cast<std::uint64_t>(entry_size);
    if (required_table_size != static_cast<std::uint64_t>(table_size)) {
      add_issue(result.report, AuditErrorCode::RamdiskTableSizeMismatch,
                2112U,
                "vendor_ramdisk_table_size is not entry_num * entry_size");
    }
  }

  std::uint64_t vendor_ramdisk_allocation = 0U;
  std::uint64_t dtb_allocation = 0U;
  std::uint64_t table_allocation = 0U;
  std::uint64_t bootconfig_allocation = 0U;
  const std::uint64_t header_end = static_cast<std::uint64_t>(page_size);
  std::uint64_t vendor_ramdisk_offset = header_end;
  std::uint64_t dtb_offset = 0U;
  std::uint64_t table_offset = 0U;
  std::uint64_t bootconfig_offset = 0U;
  std::uint64_t declared_size = 0U;
  bool layout_valid = true;

  if (!checked_align_up(vendor_ramdisk_size, page_size,
                        vendor_ramdisk_allocation) ||
      !checked_add(vendor_ramdisk_offset, vendor_ramdisk_allocation,
                   dtb_offset) ||
      !checked_align_up(dtb_size, page_size, dtb_allocation) ||
      !checked_add(dtb_offset, dtb_allocation, table_offset)) {
    add_issue(result.report, AuditErrorCode::SectionOverflow, 0U,
              "vendor_boot section layout overflows 64-bit arithmetic");
    layout_valid = false;
  }

  if (layout_valid && header_version == 4U) {
    if (!checked_align_up(table_size, page_size, table_allocation) ||
        !checked_add(table_offset, table_allocation, bootconfig_offset) ||
        !checked_align_up(bootconfig_size, page_size,
                          bootconfig_allocation) ||
        !checked_add(bootconfig_offset, bootconfig_allocation,
                     declared_size)) {
      add_issue(result.report, AuditErrorCode::SectionOverflow, 0U,
                "vendor_boot v4 section layout overflows 64-bit arithmetic");
      layout_valid = false;
    }
  } else if (layout_valid) {
    table_offset = dtb_offset + dtb_allocation;
    bootconfig_offset = table_offset;
    declared_size = table_offset;
  }

  result.image.header = ByteRange{0U, header_end};
  result.image.vendor_ramdisk =
      ByteRange{vendor_ramdisk_offset,
                static_cast<std::uint64_t>(vendor_ramdisk_size)};
  result.image.dtb =
      ByteRange{dtb_offset, static_cast<std::uint64_t>(dtb_size)};
  result.image.vendor_ramdisk_table =
      ByteRange{table_offset, static_cast<std::uint64_t>(table_size)};
  result.image.bootconfig =
      ByteRange{bootconfig_offset, static_cast<std::uint64_t>(bootconfig_size)};
  result.image.declared_size = declared_size;

  if (!layout_valid) {
    return result;
  }

  if (declared_size > total) {
    add_issue(result.report, AuditErrorCode::SectionOutOfBounds, total,
              "declared vendor_boot sections exceed the supplied image");
    return result;
  }

  if (header_version == 4U) {
    const std::uint64_t required_table_size =
        static_cast<std::uint64_t>(entry_num) *
        static_cast<std::uint64_t>(entry_size);
    if (entry_size >= kVendorRamdiskTableEntrySizeMin &&
        required_table_size <= static_cast<std::uint64_t>(table_size) &&
        range_fits(table_offset, required_table_size, total)) {
      std::uint64_t size_sum = 0U;
      bool size_sum_valid = true;
      std::set<std::string> names;
      std::vector<std::pair<std::uint64_t, std::uint64_t>> occupied_ranges;
      occupied_ranges.reserve(static_cast<std::size_t>(entry_num));

      for (std::uint32_t index = 0U; index < entry_num; ++index) {
        const std::uint64_t entry_offset =
            table_offset +
            static_cast<std::uint64_t>(index) *
                static_cast<std::uint64_t>(entry_size);
        std::uint32_t ramdisk_size = 0U;
        std::uint32_t ramdisk_offset = 0U;
        std::uint32_t ramdisk_type = 0U;
        if (!read_u32(data, total, entry_offset, ramdisk_size) ||
            !read_u32(data, total, entry_offset + 4U, ramdisk_offset) ||
            !read_u32(data, total, entry_offset + 8U, ramdisk_type)) {
          add_issue(result.report, AuditErrorCode::RamdiskTableBounds,
                    entry_offset, "ramdisk table entry is truncated");
          size_sum_valid = false;
          continue;
        }

        VendorRamdiskEntryInfo entry;
        entry.ramdisk_size = ramdisk_size;
        entry.ramdisk_offset = ramdisk_offset;
        entry.ramdisk_type = ramdisk_type;
        static_cast<void>(extract_entry_name(data, total,
                                             entry_offset + 12U,
                                             entry.ramdisk_name,
                                             result.report));
        for (std::size_t board_index = 0U; board_index < 16U; ++board_index) {
          std::uint32_t board_id = 0U;
          if (!read_u32(data, total,
                        entry_offset + 44U +
                            static_cast<std::uint64_t>(board_index) * 4U,
                        board_id)) {
            add_issue(result.report, AuditErrorCode::RamdiskTableBounds,
                      entry_offset, "ramdisk table board_id is truncated");
            break;
          }
          entry.board_id[board_index] = board_id;
        }

        if (ramdisk_type < 1U || ramdisk_type > 3U) {
          add_issue(result.report, AuditErrorCode::RamdiskEntryInvalidType,
                    entry_offset + 8U,
                    "ramdisk_type must be PLATFORM, RECOVERY, or DLKM");
        }

        const std::uint64_t entry_begin =
            static_cast<std::uint64_t>(ramdisk_offset);
        const std::uint64_t entry_end =
            entry_begin + static_cast<std::uint64_t>(ramdisk_size);
        if (ramdisk_size == 0U ||
            entry_begin >= static_cast<std::uint64_t>(vendor_ramdisk_size) ||
            entry_end >
                static_cast<std::uint64_t>(vendor_ramdisk_size)) {
          add_issue(result.report,
                    AuditErrorCode::RamdiskTableEntryOutOfRange,
                    entry_offset,
                    "ramdisk entry is outside [0, vendor_ramdisk_size)");
        } else {
          occupied_ranges.emplace_back(entry_begin, entry_end);
        }

        if (!checked_add(size_sum, static_cast<std::uint64_t>(ramdisk_size),
                         size_sum)) {
          size_sum_valid = false;
          add_issue(result.report, AuditErrorCode::RamdiskTableSizeMismatch,
                    entry_offset, "ramdisk entry sizes overflow 64-bit sum");
        }

        if (!entry.ramdisk_name.empty() &&
            !names.insert(entry.ramdisk_name).second) {
          add_issue(result.report, AuditErrorCode::RamdiskTableDuplicateName,
                    entry_offset + 12U,
                    "duplicate ramdisk_name in vendor_ramdisk_table");
        }

        entry.range =
            ByteRange{vendor_ramdisk_offset + entry_begin,
                      static_cast<std::uint64_t>(ramdisk_size)};
        result.image.ramdisk_entries.push_back(std::move(entry));
      }

      std::sort(occupied_ranges.begin(), occupied_ranges.end());
      for (std::size_t index = 1U; index < occupied_ranges.size(); ++index) {
        if (occupied_ranges[index].first <
            occupied_ranges[index - 1U].second) {
          add_issue(result.report, AuditErrorCode::RamdiskTableOverlap,
                    table_offset,
                    "vendor_ramdisk_table entries have overlapping ranges");
          break;
        }
      }

      if (size_sum_valid &&
          size_sum != static_cast<std::uint64_t>(vendor_ramdisk_size)) {
        add_issue(result.report, AuditErrorCode::RamdiskTableSizeMismatch,
                  table_offset,
                  "sum of ramdisk entry sizes does not equal "
                  "vendor_ramdisk_size");
      }
    }
  }

  if (header_version == 4U) {
    inspect_bootconfig(data, total, result.image.bootconfig, result.report);
  }

  if (header_size <= page_size) {
    inspect_zero_padding(data, total,
                         static_cast<std::uint64_t>(header_size),
                         static_cast<std::uint64_t>(page_size),
                         "vendor_boot header", result.report);
  }
  inspect_zero_padding(
      data, total,
      vendor_ramdisk_offset +
          static_cast<std::uint64_t>(vendor_ramdisk_size),
      vendor_ramdisk_offset + vendor_ramdisk_allocation, "vendor ramdisk",
      result.report);
  inspect_zero_padding(data, total,
                       dtb_offset + static_cast<std::uint64_t>(dtb_size),
                       dtb_offset + dtb_allocation, "dtb", result.report);
  if (header_version == 4U) {
    inspect_zero_padding(
        data, total, table_offset + static_cast<std::uint64_t>(table_size),
        table_offset + table_allocation, "vendor_ramdisk_table",
        result.report);
    inspect_zero_padding(
        data, total,
        bootconfig_offset + static_cast<std::uint64_t>(bootconfig_size),
        bootconfig_offset + bootconfig_allocation, "bootconfig",
        result.report);
  }
  inspect_trailing_data(data, declared_size, total, result.report);
  return result;
}

VendorBootImageAuditResult ImageAuditor::AuditVendorBootImage(
    const std::vector<std::uint8_t>& data) const {
  return AuditVendorBootImage(data.data(), data.size());
}

FirmwareAuditResult ImageAuditor::AuditFirmware(
    const std::uint8_t* boot_data, std::size_t boot_size,
    const std::uint8_t* vendor_data, std::size_t vendor_size) const {
  FirmwareAuditResult result;
  result.boot = AuditBootImage(boot_data, boot_size);
  result.vendor_boot = AuditVendorBootImage(vendor_data, vendor_size);
  return result;
}

}  // namespace android_boot_audit
