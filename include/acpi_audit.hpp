#ifndef ACPI_AUDIT_HPP
#define ACPI_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace acpi_audit {

constexpr std::size_t kRsdpV2Size = 36U;
constexpr std::size_t kStandardTableHeaderSize = 36U;

using MemoryReader = std::function<bool(std::uint64_t address, void* buffer,
                                        std::size_t length)>;

enum class Severity : std::uint8_t {
  Warning = 0,
  Error = 1,
};

enum class FindingCode : std::uint8_t {
  InvalidRsdpMagic,
  RsdpTooSmall,
  InvalidRsdpChecksum,
  InvalidRsdpLength,
  UnsupportedRsdpRevision,
  InvalidRsdpXsdtAddress,
  InvalidXsdtSignature,
  InvalidXsdtLength,
  InvalidXsdtEntryAlignment,
  TooManyXsdtEntries,
  InvalidTableSignature,
  InvalidTableLength,
  InvalidTableChecksum,
  TableReadFailure,
  DuplicateDsdt,
  PkgLengthTruncated,
  PkgLengthReservedBits,
  PkgLengthOutOfBounds,
  InvalidNamePath,
  InvalidContainer,
  NestingTooDeep,
  NonConstantRegionOperand,
  InvalidOperationRegion,
  SystemMemoryWrap,
  SystemMemoryOverlap,
  SystemIoOutOfRange,
  SystemIoRestricted,
  UnauthorizedDynamicLoad,
  InvalidPolicyRange,
};

const char* to_string(FindingCode code) noexcept;
const char* to_string(Severity severity) noexcept;

struct Finding {
  FindingCode code = FindingCode::TableReadFailure;
  Severity severity = Severity::Error;
  std::string message;
  std::string table_signature;
  std::uint64_t table_address = 0U;
  std::size_t offset = 0U;
};

struct AddressRange {
  std::string name;
  std::uint64_t base = 0U;
  std::uint64_t length = 0U;
};

// An authorization can be narrowed by table signature/address and AML offset.
// Empty signature and zero address act as wildcards.
struct DynamicLoadAuthorization {
  std::string table_signature;
  std::uint64_t table_address = 0U;
  std::size_t aml_offset = 0U;
  bool match_any_offset = false;
};

struct AuditPolicy {
  std::vector<AddressRange> protected_physical_ranges;
  std::vector<AddressRange> denied_io_port_ranges;

  // Exact-offset authorizations for Load/LoadTable opcodes.
  std::vector<DynamicLoadAuthorization> allowed_dynamic_loads;

  // Optional operand-level allowlists. LoadTable signatures are compared to
  // the leading SignatureString operand; Load paths are compared to the
  // normalized NameString operand (for example, "TBL_" is reported as "TBL").
  std::vector<std::string> allowed_load_table_signatures;
  std::vector<std::string> allowed_load_paths;

  std::size_t max_table_length = 64U * 1024U * 1024U;
  std::size_t max_xsdt_entries = 65536U;
  std::size_t max_container_depth = 64U;
  bool reject_nonconstant_region_operands = true;

  // Adds conservative x86 firmware/legacy protected ranges and high-risk
  // legacy I/O port ranges. Host-specific kernel, SMRAM, and hypervisor
  // ranges should still be appended by the caller.
  static AuditPolicy host_baseline();
};

struct TableInfo {
  std::string signature;
  std::uint64_t address = 0U;
  std::uint32_t length = 0U;
  std::uint8_t revision = 0U;
  bool checksum_valid = false;
  bool aml_parsed = false;
};

struct OperationRegionInfo {
  std::string path;
  std::uint8_t region_space = 0U;
  std::uint64_t offset = 0U;
  std::uint64_t length = 0U;
  std::string table_signature;
  std::uint64_t table_address = 0U;
  // Offset relative to the first AML byte, immediately after the 36-byte
  // table header.
  std::size_t aml_offset = 0U;
  bool operands_constant = true;
};

struct DynamicLoadInfo {
  bool is_load_table = false;
  std::string containing_table_signature;
  std::uint64_t containing_table_address = 0U;
  std::size_t aml_offset = 0U;
  std::string target;
  bool authorized = false;
};

struct AuditReport {
  std::vector<Finding> findings;
  std::vector<TableInfo> tables;
  std::vector<OperationRegionInfo> regions;
  std::vector<DynamicLoadInfo> dynamic_loads;

  bool safe() const noexcept;
  bool valid() const noexcept;
};

enum class PkgLengthStatus : std::uint8_t {
  Ok,
  Truncated,
  ReservedBitsSet,
};

struct PkgLengthResult {
  PkgLengthStatus status = PkgLengthStatus::Truncated;
  std::uint32_t value = 0U;
  std::uint8_t encoded_bytes = 0U;

  bool ok() const noexcept { return status == PkgLengthStatus::Ok; }
};

// Decodes one AML PkgLength value at the supplied offset. The value includes
// the PkgLength encoding itself, as required by ACPI 6.4.
PkgLengthResult decode_pkg_length(const std::uint8_t* data,
                                  std::size_t size) noexcept;
PkgLengthResult decode_pkg_length(const std::uint8_t* data, std::size_t size,
                                  std::size_t offset) noexcept;

// Audits an RSDP image, then follows XsdtAddress through the physical memory
// callback. The RSDP itself is supplied by the caller.
AuditReport audit_firmware(const void* rsdp, std::size_t rsdp_length,
                           const MemoryReader& reader,
                           const AuditPolicy& policy =
                               AuditPolicy::host_baseline());

AuditReport audit_firmware(const std::vector<std::uint8_t>& rsdp,
                           const MemoryReader& reader,
                           const AuditPolicy& policy =
                               AuditPolicy::host_baseline());

// Reads a 36-byte RSDP v2 image from the callback before auditing the chain.
AuditReport audit_firmware_at(std::uint64_t rsdp_address,
                              const MemoryReader& reader,
                              const AuditPolicy& policy =
                                  AuditPolicy::host_baseline());

}  // namespace acpi_audit

#endif  // ACPI_AUDIT_HPP
