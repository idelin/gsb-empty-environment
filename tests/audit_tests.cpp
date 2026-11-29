#include "android_boot_audit/audit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void fail(const char* file, int line, const char* expression) {
  std::cerr << file << ':' << line << ": check failed: " << expression << '\n';
  ++g_failures;
}

#define CHECK(expression) \
  do {                    \
    if (!(expression)) {  \
      fail(__FILE__, __LINE__, #expression); \
    }                     \
  } while (false)

constexpr std::uint32_t make_os_version(std::uint32_t major,
                                        std::uint32_t minor,
                                        std::uint32_t patch,
                                        std::uint32_t year,
                                        std::uint32_t month) {
  return ((major & 0x7fU) << 25U) | ((minor & 0x7fU) << 18U) |
         ((patch & 0x7fU) << 11U) |
         (((year - 2000U) & 0x7fU) << 4U) | (month & 0x0fU);
}

std::size_t align_up(std::size_t value, std::size_t alignment) {
  const std::size_t remainder = value % alignment;
  return remainder == 0U ? value : value + alignment - remainder;
}

void write_u32(std::vector<std::uint8_t>& data, std::size_t offset,
               std::uint32_t value) {
  data[offset] = static_cast<std::uint8_t>(value & 0xffU);
  data[offset + 1U] =
      static_cast<std::uint8_t>((value >> 8U) & 0xffU);
  data[offset + 2U] =
      static_cast<std::uint8_t>((value >> 16U) & 0xffU);
  data[offset + 3U] =
      static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

void write_u64(std::vector<std::uint8_t>& data, std::size_t offset,
               std::uint64_t value) {
  write_u32(data, offset, static_cast<std::uint32_t>(value & 0xffffffffU));
  write_u32(data, offset + 4U,
            static_cast<std::uint32_t>(value >> 32U));
}

void write_bytes(std::vector<std::uint8_t>& data, std::size_t offset,
                 std::string_view value) {
  for (std::size_t index = 0U; index < value.size(); ++index) {
    data[offset + index] = static_cast<std::uint8_t>(value[index]);
  }
}

void write_cstring(std::vector<std::uint8_t>& data, std::size_t offset,
                   std::size_t field_size, std::string_view value) {
  const std::size_t copy_size = std::min(field_size - 1U, value.size());
  write_bytes(data, offset, value.substr(0U, copy_size));
  data[offset + copy_size] = 0U;
}

void fill_pattern(std::vector<std::uint8_t>& data, std::size_t offset,
                  std::size_t size, std::uint8_t seed) {
  for (std::size_t index = 0U; index < size; ++index) {
    data[offset + index] =
        static_cast<std::uint8_t>(seed + static_cast<std::uint8_t>(index));
  }
}

void dump_report(const char* label, const android_boot_audit::AuditReport& report) {
  for (const auto& issue : report.issues) {
    std::cerr << label << ": " << android_boot_audit::to_string(issue.code)
              << " at " << issue.offset << ": " << issue.message << '\n';
  }
}

void check_ok(const char* label,
              const android_boot_audit::AuditReport& report) {
  CHECK(report.ok());
  if (!report.ok()) {
    dump_report(label, report);
  }
}

void check_has(const char* label,
               const android_boot_audit::AuditReport& report,
               android_boot_audit::AuditErrorCode code) {
  CHECK(report.has(code));
  if (!report.has(code)) {
    dump_report(label, report);
  }
}

struct BootOptions {
  std::uint32_t version{4U};
  std::uint32_t kernel_size{0x1234U};
  std::uint32_t ramdisk_size{0x567U};
  std::uint32_t signature_size{0x100U};
  std::uint32_t os_version{make_os_version(6U, 1U, 0U, 2025U, 6U)};
  std::string cmdline{
      "console=ttyMSM0 androidboot.hardware=cutf_cvm "
      "androidboot.selinux=enforcing"};
  std::uint32_t header_size_override{0U};
};

struct BootFixture {
  std::vector<std::uint8_t> bytes;
};

BootFixture make_boot_image(const BootOptions& options) {
  constexpr std::size_t kPage = 4096U;
  const std::uint32_t header_size =
      options.header_size_override == 0U
          ? (options.version == 4U ? android_boot_audit::kBootHeaderSizeV4
                                   : android_boot_audit::kBootHeaderSizeV3)
          : options.header_size_override;
  const std::uint32_t signature_size =
      options.version == 4U ? options.signature_size : 0U;
  const std::size_t kernel_offset = kPage;
  const std::size_t ramdisk_offset =
      kernel_offset + align_up(options.kernel_size, kPage);
  const std::size_t signature_offset =
      ramdisk_offset + align_up(options.ramdisk_size, kPage);
  const std::size_t total =
      signature_offset + align_up(signature_size, kPage);

  std::vector<std::uint8_t> data(total, 0U);
  write_bytes(data, 0U, "ANDROID!");
  write_u32(data, 8U, options.kernel_size);
  write_u32(data, 12U, options.ramdisk_size);
  write_u32(data, 16U, options.os_version);
  write_u32(data, 20U, header_size);
  write_u32(data, 40U, options.version);
  write_cstring(data, 44U, android_boot_audit::kBootCmdlineSize,
                options.cmdline);
  if (options.version == 4U) {
    write_u32(data, 1580U, signature_size);
  }

  fill_pattern(data, kernel_offset, options.kernel_size, 0x31U);
  fill_pattern(data, ramdisk_offset, options.ramdisk_size, 0x71U);
  if (signature_size > 0U) {
    fill_pattern(data, signature_offset, signature_size, 0x91U);
  }
  return BootFixture{std::move(data)};
}

struct RamdiskSpec {
  std::uint32_t size{0U};
  std::uint32_t offset{0U};
  std::uint32_t type{0U};
  std::string name;
};

struct VendorOptions {
  std::uint32_t version{4U};
  std::uint32_t page_size{4096U};
  std::uint32_t vendor_ramdisk_size{9000U};
  std::vector<RamdiskSpec> entries{
      RamdiskSpec{4000U, 0U, 1U, "platform"},
      RamdiskSpec{3000U, 4000U, 2U, "recovery"},
      RamdiskSpec{2000U, 7000U, 3U, "dlkm"}};
  std::uint32_t dtb_size{512U};
  std::uint64_t dtb_addr{0x01f00000U};
  std::string cmdline{
      "androidboot.hardware=cutf_cvm androidboot.selinux=enforcing"};
  std::string bootconfig_payload{
      "androidboot.hardware=cutf_cvm\n"
      "androidboot.selinux=enforcing\n"};
  std::uint32_t table_size_override{std::numeric_limits<std::uint32_t>::max()};
  std::uint32_t entry_size{108U};
};

struct VendorFixture {
  std::vector<std::uint8_t> bytes;
  std::size_t table_offset{0U};
  std::size_t bootconfig_offset{0U};
  std::size_t bootconfig_payload_size{0U};
};

VendorFixture make_vendor_boot_image(const VendorOptions& options) {
  const std::size_t page = options.page_size;
  const std::uint32_t header_size =
      options.version == 4U ? android_boot_audit::kVendorBootHeaderSizeV4
                            : android_boot_audit::kVendorBootHeaderSizeV3;
  const std::uint32_t computed_table_size =
      static_cast<std::uint32_t>(
          options.entries.size() * static_cast<std::size_t>(options.entry_size));
  const std::uint32_t table_size =
      options.version == 4U
          ? (options.table_size_override ==
                     std::numeric_limits<std::uint32_t>::max()
                 ? computed_table_size
                 : options.table_size_override)
          : 0U;
  const std::size_t bootconfig_payload_size =
      options.version == 4U ? options.bootconfig_payload.size() : 0U;
  const std::uint32_t bootconfig_size =
      options.version == 4U
          ? static_cast<std::uint32_t>(
                bootconfig_payload_size +
                android_boot_audit::kBootconfigTrailerSize)
          : 0U;

  const std::size_t vendor_ramdisk_offset = page;
  const std::size_t dtb_offset =
      vendor_ramdisk_offset + align_up(options.vendor_ramdisk_size, page);
  const std::size_t table_offset =
      dtb_offset + align_up(options.dtb_size, page);
  const std::size_t bootconfig_offset =
      table_offset + align_up(table_size, page);
  const std::size_t total =
      options.version == 4U
          ? bootconfig_offset + align_up(bootconfig_size, page)
          : bootconfig_offset;

  std::vector<std::uint8_t> data(total, 0U);
  write_bytes(data, 0U, "VNDRBOOT");
  write_u32(data, 8U, options.version);
  write_u32(data, 12U, options.page_size);
  write_u32(data, 16U, 0x00100000U);
  write_u32(data, 20U, 0x01000000U);
  write_u32(data, 24U, options.vendor_ramdisk_size);
  write_cstring(data, 28U, android_boot_audit::kVendorBootCmdlineSize,
                options.cmdline);
  write_u32(data, 2076U, 0x00000100U);
  write_cstring(data, 2080U, 16U, "vendor_boot");
  write_u32(data, 2096U, header_size);
  write_u32(data, 2100U, options.dtb_size);
  write_u64(data, 2104U, options.dtb_addr);
  if (options.version == 4U) {
    write_u32(data, 2112U, table_size);
    write_u32(
        data, 2116U,
        static_cast<std::uint32_t>(options.entries.size()));
    write_u32(data, 2120U, options.entry_size);
    write_u32(data, 2124U, bootconfig_size);
  }

  fill_pattern(data, vendor_ramdisk_offset, options.vendor_ramdisk_size,
               0x21U);
  fill_pattern(data, dtb_offset, options.dtb_size, 0x41U);

  if (options.version == 4U) {
    for (std::size_t index = 0U; index < options.entries.size(); ++index) {
      const RamdiskSpec& entry = options.entries[index];
      const std::size_t entry_offset =
          table_offset + index * options.entry_size;
      if (entry_offset + android_boot_audit::kVendorRamdiskTableEntrySizeMin >
          data.size()) {
        break;
      }
      write_u32(data, entry_offset, entry.size);
      write_u32(data, entry_offset + 4U, entry.offset);
      write_u32(data, entry_offset + 8U, entry.type);
      write_cstring(data, entry_offset + 12U,
                    android_boot_audit::kRamdiskNameSize, entry.name);
    }

    const std::size_t payload_offset = bootconfig_offset;
    write_bytes(data, payload_offset, options.bootconfig_payload);
    std::uint32_t checksum = 0U;
    for (const char character : options.bootconfig_payload) {
      checksum += static_cast<std::uint32_t>(
          static_cast<unsigned char>(character));
    }
    const std::size_t trailer_offset =
        payload_offset + bootconfig_payload_size;
    write_u32(data, trailer_offset, checksum);
    write_u32(data, trailer_offset + 4U,
              static_cast<std::uint32_t>(bootconfig_payload_size));
    write_bytes(data, trailer_offset + 8U, "#BOOTCONFIG\n");
  }

  return VendorFixture{std::move(data), table_offset, bootconfig_offset,
                       bootconfig_payload_size};
}

android_boot_audit::AuditPolicy make_policy() {
  android_boot_audit::AuditPolicy policy;
  policy.minimum_os_version.major = 6U;
  policy.minimum_os_version.minor = 1U;
  policy.minimum_os_version.patch = 0U;
  policy.minimum_os_version.security_patch_year = 2025U;
  policy.minimum_os_version.security_patch_month = 1U;
  return policy;
}

void test_valid_v4_pair() {
  const android_boot_audit::ImageAuditor auditor(make_policy());
  const BootFixture boot = make_boot_image(BootOptions{});
  const VendorFixture vendor = make_vendor_boot_image(VendorOptions{});

  const auto boot_result = auditor.AuditBootImage(boot.bytes);
  check_ok("boot v4", boot_result.report);
  CHECK(boot_result.image.header_version == 4U);
  CHECK(boot_result.image.header_size == 1584U);
  CHECK(boot_result.image.header.offset == 0U);
  CHECK(boot_result.image.header.size == 4096U);
  CHECK(boot_result.image.kernel.offset == 4096U);
  CHECK(boot_result.image.kernel.size == 0x1234U);
  CHECK(boot_result.image.ramdisk.offset == 4096U + 8192U);
  CHECK(boot_result.image.ramdisk.size == 0x567U);
  CHECK(boot_result.image.signature.offset == 4096U + 8192U + 4096U);
  CHECK(boot_result.image.signature.size == 0x100U);
  CHECK(boot_result.image.declared_size == 20480U);
  CHECK(boot_result.image.os.major == 6U);
  CHECK(boot_result.image.os.minor == 1U);
  CHECK(boot_result.image.os.patch == 0U);
  CHECK(boot_result.image.os.security_patch_year == 2025U);
  CHECK(boot_result.image.os.security_patch_month == 6U);

  const auto vendor_result = auditor.AuditVendorBootImage(vendor.bytes);
  check_ok("vendor_boot v4", vendor_result.report);
  CHECK(vendor_result.image.header_version == 4U);
  CHECK(vendor_result.image.page_size == 4096U);
  CHECK(vendor_result.image.header_size == 2128U);
  CHECK(vendor_result.image.ramdisk_entries.size() == 3U);
  if (vendor_result.image.ramdisk_entries.size() == 3U) {
    CHECK(vendor_result.image.ramdisk_entries[0U].ramdisk_name == "platform");
    CHECK(vendor_result.image.ramdisk_entries[1U].ramdisk_name == "recovery");
    CHECK(vendor_result.image.ramdisk_entries[2U].ramdisk_name == "dlkm");
    CHECK(vendor_result.image.ramdisk_entries[0U].range.offset == 4096U);
    CHECK(vendor_result.image.ramdisk_entries[2U].range.offset ==
          4096U + 7000U);
  }
  CHECK(vendor_result.image.vendor_ramdisk.offset == 4096U);
  CHECK(vendor_result.image.vendor_ramdisk.size == 9000U);
  CHECK(vendor_result.image.bootconfig_size ==
        vendor.bootconfig_payload_size +
            android_boot_audit::kBootconfigTrailerSize);

  const auto firmware =
      auditor.AuditFirmware(boot.bytes.data(), boot.bytes.size(),
                           vendor.bytes.data(), vendor.bytes.size());
  CHECK(firmware.ok());
}

void test_valid_v3_images() {
  const android_boot_audit::ImageAuditor auditor(make_policy());
  BootOptions boot_options;
  boot_options.version = 3U;
  boot_options.signature_size = 0x100U;
  const BootFixture boot = make_boot_image(boot_options);

  VendorOptions vendor_options;
  vendor_options.version = 3U;
  const VendorFixture vendor = make_vendor_boot_image(vendor_options);

  const auto boot_result = auditor.AuditBootImage(boot.bytes);
  check_ok("boot v3", boot_result.report);
  CHECK(boot_result.image.signature.size == 0U);
  CHECK(boot_result.image.declared_size == 16384U);

  const auto vendor_result = auditor.AuditVendorBootImage(vendor.bytes);
  check_ok("vendor_boot v3", vendor_result.report);
  CHECK(vendor_result.image.vendor_ramdisk_table_size == 0U);
  CHECK(vendor_result.image.bootconfig_size == 0U);
  CHECK(vendor_result.image.ramdisk_entries.empty());
}

void test_ramdisk_overlap_and_total_mismatch() {
  const android_boot_audit::ImageAuditor auditor(make_policy());

  VendorOptions overlap_options;
  overlap_options.entries = {
      RamdiskSpec{5000U, 0U, 1U, "platform"},
      RamdiskSpec{3000U, 4000U, 2U, "recovery"},
      RamdiskSpec{1000U, 8000U, 3U, "dlkm"}};
  const VendorFixture overlap =
      make_vendor_boot_image(overlap_options);
  const auto overlap_result = auditor.AuditVendorBootImage(overlap.bytes);
  check_has("overlap", overlap_result.report,
            android_boot_audit::AuditErrorCode::RamdiskTableOverlap);

  VendorOptions mismatch_options;
  mismatch_options.entries = {
      RamdiskSpec{4000U, 0U, 1U, "platform"},
      RamdiskSpec{3000U, 4000U, 2U, "recovery"},
      RamdiskSpec{1000U, 7000U, 3U, "dlkm"}};
  const VendorFixture mismatch =
      make_vendor_boot_image(mismatch_options);
  const auto mismatch_result = auditor.AuditVendorBootImage(mismatch.bytes);
  check_has("size mismatch", mismatch_result.report,
            android_boot_audit::AuditErrorCode::RamdiskTableSizeMismatch);

  VendorOptions duplicate_options;
  duplicate_options.entries = {
      RamdiskSpec{4000U, 0U, 1U, "platform"},
      RamdiskSpec{3000U, 4000U, 2U, "platform"},
      RamdiskSpec{2000U, 7000U, 3U, "dlkm"}};
  const auto duplicate_result = auditor.AuditVendorBootImage(
      make_vendor_boot_image(duplicate_options).bytes);
  check_has("duplicate name", duplicate_result.report,
            android_boot_audit::AuditErrorCode::RamdiskTableDuplicateName);
}

void test_bootconfig_integrity() {
  const android_boot_audit::ImageAuditor auditor(make_policy());
  const VendorFixture fixture = make_vendor_boot_image(VendorOptions{});

  VendorFixture checksum_tampered = fixture;
  checksum_tampered.bytes[checksum_tampered.bootconfig_offset] =
      static_cast<std::uint8_t>(
          checksum_tampered.bytes[checksum_tampered.bootconfig_offset] ^ 0x01U);
  const auto checksum_result =
      auditor.AuditVendorBootImage(checksum_tampered.bytes);
  check_has("checksum", checksum_result.report,
            android_boot_audit::AuditErrorCode::BootconfigChecksumMismatch);

  VendorFixture length_tampered = fixture;
  write_u32(length_tampered.bytes,
            length_tampered.bootconfig_offset +
                length_tampered.bootconfig_payload_size + 4U,
            1U);
  const auto length_result =
      auditor.AuditVendorBootImage(length_tampered.bytes);
  check_has("length", length_result.report,
            android_boot_audit::AuditErrorCode::BootconfigLengthMismatch);

  VendorFixture magic_tampered = fixture;
  const std::size_t magic_last_byte =
      magic_tampered.bootconfig_offset +
      magic_tampered.bootconfig_payload_size +
      android_boot_audit::kBootconfigTrailerSize - 1U;
  magic_tampered.bytes[magic_last_byte] = static_cast<std::uint8_t>('X');
  const auto magic_result =
      auditor.AuditVendorBootImage(magic_tampered.bytes);
  check_has("magic", magic_result.report,
            android_boot_audit::AuditErrorCode::InvalidBootconfigTrailer);
}

void test_cmdline_and_bootconfig_injection() {
  const android_boot_audit::ImageAuditor auditor(make_policy());

  const std::vector<std::string> injections{
      "console=ttyMSM0 androidboot.selinux=permissive",
      "console=ttyMSM0 enforcing=0",
      "console=ttyMSM0 androidboot.veritymode=logging",
      "console=ttyMSM0 init=/evil",
      "console=ttyMSM0 nokaslr",
      "console=ttyMSM0 androidboot.selinux=permissive nokaslr"};
  for (const std::string& cmdline : injections) {
    BootOptions options;
    options.cmdline = cmdline;
    const auto result = auditor.AuditBootImage(
        make_boot_image(options).bytes);
    check_has("cmdline injection", result.report,
              android_boot_audit::AuditErrorCode::ForbiddenBootParameter);
  }

  BootOptions control_options;
  control_options.cmdline = std::string("console=ttyMSM0") + '\x01';
  const auto control_result =
      auditor.AuditBootImage(make_boot_image(control_options).bytes);
  check_has("control", control_result.report,
            android_boot_audit::AuditErrorCode::ControlCharacter);

  VendorOptions bootconfig_options;
  bootconfig_options.bootconfig_payload =
      "androidboot.hardware=cutf_cvm\n"
      "androidboot.selinux=permissive\n";
  const auto bootconfig_result = auditor.AuditVendorBootImage(
      make_vendor_boot_image(bootconfig_options).bytes);
  check_has("bootconfig injection", bootconfig_result.report,
            android_boot_audit::AuditErrorCode::ForbiddenBootParameter);

  VendorOptions bootconfig_control_options;
  bootconfig_control_options.bootconfig_payload =
      std::string("androidboot.hardware=cutf_cvm") + '\x01' + '\n';
  const auto bootconfig_control_result = auditor.AuditVendorBootImage(
      make_vendor_boot_image(bootconfig_control_options).bytes);
  check_has("bootconfig control", bootconfig_control_result.report,
            android_boot_audit::AuditErrorCode::ControlCharacter);

  VendorOptions vendor_cmdline_options;
  vendor_cmdline_options.cmdline = "nokaslr";
  const auto vendor_cmdline_result = auditor.AuditVendorBootImage(
      make_vendor_boot_image(vendor_cmdline_options).bytes);
  check_has("vendor cmdline injection", vendor_cmdline_result.report,
            android_boot_audit::AuditErrorCode::ForbiddenBootParameter);
}

void test_security_patch_rollback() {
  const android_boot_audit::ImageAuditor auditor(make_policy());
  BootOptions options;
  options.os_version = make_os_version(6U, 1U, 0U, 2024U, 12U);
  const auto result =
      auditor.AuditBootImage(make_boot_image(options).bytes);
  check_has("rollback", result.report,
            android_boot_audit::AuditErrorCode::SecurityPatchRollback);
}

void test_hidden_trailing_data() {
  const android_boot_audit::ImageAuditor auditor(make_policy());

  BootFixture boot = make_boot_image(BootOptions{});
  const std::size_t boot_declared_size = boot.bytes.size();
  boot.bytes.resize(boot_declared_size + 4096U, 0U);
  boot.bytes[boot_declared_size + 4095U] = 0x45U;
  const auto boot_result = auditor.AuditBootImage(boot.bytes);
  check_has("boot tail", boot_result.report,
            android_boot_audit::AuditErrorCode::HiddenTrailingData);

  VendorFixture vendor = make_vendor_boot_image(VendorOptions{});
  const std::size_t vendor_declared_size = vendor.bytes.size();
  vendor.bytes.resize(vendor_declared_size + 4096U, 0U);
  vendor.bytes[vendor_declared_size + 4095U] = 0x90U;
  const auto vendor_result = auditor.AuditVendorBootImage(vendor.bytes);
  check_has("vendor tail", vendor_result.report,
            android_boot_audit::AuditErrorCode::HiddenTrailingData);
}

void test_nonzero_alignment_padding() {
  const android_boot_audit::ImageAuditor auditor(make_policy());
  BootFixture boot = make_boot_image(BootOptions{});
  boot.bytes[1584U] = 0x7fU;
  const auto result = auditor.AuditBootImage(boot.bytes);
  check_has("boot padding", result.report,
            android_boot_audit::AuditErrorCode::NonZeroPadding);
}

void test_header_validation() {
  const android_boot_audit::ImageAuditor auditor(make_policy());
  BootOptions options;
  options.header_size_override = 1592U;
  const auto result =
      auditor.AuditBootImage(make_boot_image(options).bytes);
  check_has("header size", result.report,
            android_boot_audit::AuditErrorCode::InvalidBootHeaderSize);
}

void test_truncated_inputs() {
  const android_boot_audit::ImageAuditor auditor(make_policy());
  const BootFixture boot = make_boot_image(BootOptions{});
  const VendorFixture vendor = make_vendor_boot_image(VendorOptions{});
  const std::vector<std::size_t> boot_sizes{
      0U, 7U, 8U, 40U, 43U, 44U, 1579U, 1580U, 4095U, 4096U, 8192U,
      static_cast<std::size_t>(boot.bytes.size())};
  for (const std::size_t size : boot_sizes) {
    const auto result = auditor.AuditBootImage(boot.bytes.data(), size);
    if (size < boot.bytes.size()) {
      CHECK(!result.report.ok());
    } else {
      check_ok("truncation boot full", result.report);
    }
  }

  const std::vector<std::size_t> vendor_sizes{
      0U, 7U, 8U, 11U, 12U, 27U, 28U, 2075U, 2076U, 2099U, 2111U,
      2112U, 2127U, 4095U, 4096U, 8192U,
      static_cast<std::size_t>(vendor.bytes.size())};
  for (const std::size_t size : vendor_sizes) {
    const auto result =
        auditor.AuditVendorBootImage(vendor.bytes.data(), size);
    if (size < vendor.bytes.size()) {
      CHECK(!result.report.ok());
    } else {
      check_ok("truncation vendor full", result.report);
    }
  }
}

}  // namespace

int main() {
  test_valid_v4_pair();
  test_valid_v3_images();
  test_ramdisk_overlap_and_total_mismatch();
  test_bootconfig_integrity();
  test_cmdline_and_bootconfig_injection();
  test_security_patch_rollback();
  test_hidden_trailing_data();
  test_nonzero_alignment_padding();
  test_header_validation();
  test_truncated_inputs();

  if (g_failures != 0) {
    std::cerr << g_failures << " test check(s) failed\n";
    return 1;
  }
  std::cout << "all android_boot_audit tests passed\n";
  return 0;
}
