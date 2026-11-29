#ifndef ANDROID_BOOT_AUDIT_AUDIT_H
#define ANDROID_BOOT_AUDIT_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace android_boot_audit {

constexpr std::uint32_t kBootImagePageSize = 4096U;
constexpr std::uint32_t kBootHeaderSizeV3 = 1580U;
constexpr std::uint32_t kBootHeaderSizeV4 = 1584U;
constexpr std::size_t kBootCmdlineSize = 1536U;
constexpr std::uint32_t kVendorBootHeaderSizeV3 = 2112U;
constexpr std::uint32_t kVendorBootHeaderSizeV4 = 2128U;
constexpr std::size_t kVendorBootCmdlineSize = 2048U;
constexpr std::uint32_t kVendorRamdiskTableEntrySizeMin = 108U;
constexpr std::size_t kRamdiskNameSize = 32U;
constexpr std::size_t kBootconfigTrailerSize = 20U;
constexpr std::size_t kBootconfigMagicSize = 12U;

struct OsVersion {
  std::uint32_t major{0U};
  std::uint32_t minor{0U};
  std::uint32_t patch{0U};
  std::uint32_t security_patch_year{0U};
  std::uint32_t security_patch_month{0U};
};

struct OsVersionBaseline {
  std::uint32_t major{0U};
  std::uint32_t minor{0U};
  std::uint32_t patch{0U};
  std::uint32_t security_patch_year{0U};
  std::uint32_t security_patch_month{0U};
};

struct AuditPolicy {
  OsVersionBaseline minimum_os_version{};
};

enum class AuditErrorCode {
  None,
  NullInput,
  Truncated,
  BadBootMagic,
  BadVendorBootMagic,
  UnsupportedBootHeaderVersion,
  UnsupportedVendorHeaderVersion,
  InvalidBootHeaderSize,
  InvalidVendorHeaderSize,
  InvalidPageSize,
  InvalidSignatureSize,
  InvalidOsVersion,
  SecurityPatchRollback,
  CmdlineNotTerminated,
  CmdlineTrailingData,
  ForbiddenBootParameter,
  ControlCharacter,
  InvalidBootconfigTrailer,
  BootconfigLengthMismatch,
  BootconfigChecksumMismatch,
  RamdiskTableBounds,
  RamdiskTableSizeMismatch,
  RamdiskTableEntryOutOfRange,
  RamdiskTableOverlap,
  RamdiskTableDuplicateName,
  RamdiskEntryInvalidType,
  RamdiskEntryInvalidName,
  InvalidDtbAddress,
  SectionOverflow,
  SectionOutOfBounds,
  NonZeroPadding,
  HiddenTrailingData
};

const char* to_string(AuditErrorCode code) noexcept;

struct AuditIssue {
  AuditErrorCode code{AuditErrorCode::None};
  std::uint64_t offset{0U};
  std::string message;
};

struct AuditReport {
  std::vector<AuditIssue> issues;

  bool ok() const noexcept { return issues.empty(); }
  bool has(AuditErrorCode code) const noexcept;
};

struct ByteRange {
  std::uint64_t offset{0U};
  std::uint64_t size{0U};
};

struct BootImageInfo {
  std::uint32_t header_version{0U};
  std::uint32_t header_size{0U};
  std::uint32_t kernel_size{0U};
  std::uint32_t ramdisk_size{0U};
  std::uint32_t signature_size{0U};
  std::uint32_t os_version{0U};
  OsVersion os{};
  std::string cmdline;
  ByteRange header{};
  ByteRange kernel{};
  ByteRange ramdisk{};
  ByteRange signature{};
  std::uint64_t declared_size{0U};
  std::uint64_t actual_size{0U};
};

struct VendorRamdiskEntryInfo {
  std::uint32_t ramdisk_size{0U};
  std::uint32_t ramdisk_offset{0U};
  std::uint32_t ramdisk_type{0U};
  std::string ramdisk_name;
  std::array<std::uint32_t, 16U> board_id{};
  ByteRange range{};
};

struct VendorBootImageInfo {
  std::uint32_t header_version{0U};
  std::uint32_t page_size{0U};
  std::uint32_t header_size{0U};
  std::uint32_t kernel_addr{0U};
  std::uint32_t ramdisk_addr{0U};
  std::uint32_t vendor_ramdisk_size{0U};
  std::uint32_t tags_addr{0U};
  std::string name;
  std::uint32_t dtb_size{0U};
  std::uint64_t dtb_addr{0U};
  std::uint32_t vendor_ramdisk_table_size{0U};
  std::uint32_t vendor_ramdisk_table_entry_num{0U};
  std::uint32_t vendor_ramdisk_table_entry_size{0U};
  std::uint32_t bootconfig_size{0U};
  std::string cmdline;
  ByteRange header{};
  ByteRange vendor_ramdisk{};
  ByteRange dtb{};
  ByteRange vendor_ramdisk_table{};
  ByteRange bootconfig{};
  std::vector<VendorRamdiskEntryInfo> ramdisk_entries;
  std::uint64_t declared_size{0U};
  std::uint64_t actual_size{0U};
};

struct BootImageAuditResult {
  AuditReport report;
  BootImageInfo image;
};

struct VendorBootImageAuditResult {
  AuditReport report;
  VendorBootImageInfo image;
};

struct FirmwareAuditResult {
  BootImageAuditResult boot;
  VendorBootImageAuditResult vendor_boot;

  bool ok() const noexcept { return boot.report.ok() && vendor_boot.report.ok(); }
};

class ImageAuditor {
 public:
  ImageAuditor() = default;
  explicit ImageAuditor(AuditPolicy policy) noexcept;

  BootImageAuditResult AuditBootImage(const std::uint8_t* data,
                                      std::size_t size) const;
  BootImageAuditResult AuditBootImage(
      const std::vector<std::uint8_t>& data) const;

  VendorBootImageAuditResult AuditVendorBootImage(const std::uint8_t* data,
                                                  std::size_t size) const;
  VendorBootImageAuditResult AuditVendorBootImage(
      const std::vector<std::uint8_t>& data) const;

  FirmwareAuditResult AuditFirmware(const std::uint8_t* boot_data,
                                    std::size_t boot_size,
                                    const std::uint8_t* vendor_data,
                                    std::size_t vendor_size) const;

 private:
  AuditPolicy policy_;
};

}  // namespace android_boot_audit

#endif  // ANDROID_BOOT_AUDIT_AUDIT_H
