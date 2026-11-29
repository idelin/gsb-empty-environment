#ifndef FIRMWARE_AUDIT_FIRMWARE_AUDIT_H
#define FIRMWARE_AUDIT_FIRMWARE_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace firmware_audit {

constexpr std::uint64_t kUefiPageSize = 4096ULL;
constexpr std::uint64_t kMcfgWindowAlignment = 1024ULL * 1024ULL;

// UEFI memory type values defined by the UEFI specification.
enum class EfiMemoryType : std::uint32_t {
  Reserved = 0,
  LoaderCode = 1,
  LoaderData = 2,
  BootServicesCode = 3,
  BootServicesData = 4,
  RuntimeServicesCode = 5,
  RuntimeServicesData = 6,
  ConventionalMemory = 7,
  UnusableMemory = 8,
  ACPIReclaimMemory = 9,
  ACPIMemoryNVS = 10,
  MemoryMappedIO = 11,
  MemoryMappedIOPortSpace = 12,
  PalCode = 13,
  PersistentMemory = 14,
  UnacceptedMemory = 15,
  MaxMemoryType = 16,
};

const char* EfiMemoryTypeName(EfiMemoryType type) noexcept;
bool IsKnownEfiMemoryType(std::uint32_t type) noexcept;

struct MemoryDescriptor {
  EfiMemoryType type = EfiMemoryType::Reserved;
  std::uint64_t physical_start = 0;
  std::uint64_t number_of_pages = 0;
};

// A raw UEFI memory map as returned by GetMemoryMap(). The first 40 bytes of
// each descriptor are standard EFI_MEMORY_DESCRIPTOR fields; larger strides
// are supported and trailing bytes are ignored.
struct UefiMemoryMapBuffer {
  std::uint32_t descriptor_size = 40;
  std::uint64_t descriptor_count = 0;
  std::vector<std::uint8_t> bytes;
};

struct MemoryMapParseResult {
  std::vector<MemoryDescriptor> descriptors;
  std::vector<std::string> errors;

  bool ok() const noexcept { return errors.empty(); }
  explicit operator bool() const noexcept { return ok(); }
};

MemoryMapParseResult ParseUefiMemoryMap(const UefiMemoryMapBuffer& buffer);

struct Smbios3Snapshot {
  // Exactly the 24-byte SMBIOS 3.x 64-bit entry point.
  std::array<std::uint8_t, 24> entry_point{};
  std::uint64_t entry_point_address = 0;
  // Raw bytes observed at the structure table address stored in the entry
  // point. It must cover the entry point's struct_table_max_size.
  std::vector<std::uint8_t> structure_table;
};

struct AcpiTableSnapshot {
  std::uint64_t physical_address = 0;
  std::vector<std::uint8_t> bytes;
};

enum class SmramRegionKind : std::uint32_t {
  Smram = 0,
  Tseg = 1,
};

struct SmramRegion {
  SmramRegionKind kind = SmramRegionKind::Smram;
  std::uint64_t physical_start = 0;
  std::uint64_t length = 0;
};

struct FirmwareAuditInput {
  Smbios3Snapshot smbios3;
  AcpiTableSnapshot mcfg;
  AcpiTableSnapshot facs;
  std::vector<MemoryDescriptor> memory_map;
  std::vector<SmramRegion> smram_tseg_regions;
};

enum class AuditCode : std::uint32_t {
  InvalidInput = 0,
  AddressOverflow,
  MemoryMapDescriptorUnknownType,
  MemoryMapDescriptorZeroPages,
  MemoryMapDescriptorOverflow,
  MemoryMapDescriptorOverlap,
  MemoryMapBufferInvalid,
  SmramRegionOverflow,
  SmbiosEntrySignature,
  SmbiosEntryLength,
  SmbiosEntryVersion,
  SmbiosEntryChecksum,
  SmbiosTableSizeInvalid,
  SmbiosTableBufferTooSmall,
  SmbiosStructureTruncated,
  SmbiosStructureLengthInvalid,
  SmbiosStringUnterminated,
  SmbiosDuplicateHandle,
  SmbiosEndOfTableMissing,
  SmbiosEntryPlacementInvalid,
  SmbiosTablePlacementInvalid,
  McfgSignature,
  McfgLengthInvalid,
  McfgChecksum,
  McfgReservedNonZero,
  McfgEntryLayoutInvalid,
  McfgBusOrderInvalid,
  McfgEntryReservedNonZero,
  McfgBaseAlignment,
  McfgWindowOverflow,
  McfgBusRangeOverlap,
  McfgPhysicalWindowOverlap,
  McfgTablePlacementInvalid,
  McfgWindowPlacementInvalid,
  McfgWindowAliasesMemory,
  FacsSignature,
  FacsLengthInvalid,
  FacsWakeAmbiguous,
  FacsWakeUnaligned,
  FacsWakeUnmapped,
  FacsWakeIllegalMemory,
  FacsWakeSmram,
  FacsTablePlacementInvalid,
  FirmwareTableOverlap,
};

struct AuditIssue {
  AuditCode code = AuditCode::InvalidInput;
  std::string message;
};

struct AuditResult {
  std::vector<AuditIssue> issues;

  bool ok() const noexcept { return issues.empty(); }
  explicit operator bool() const noexcept { return ok(); }
};

// Performs the complete SMBIOS 3.x, MCFG, FACS and UEFI memory-map cross
// isolation audit. It never throws for malformed input; every failure is
// reported in AuditResult::issues.
AuditResult AuditFirmware(const FirmwareAuditInput& input);

}  // namespace firmware_audit

#endif  // FIRMWARE_AUDIT_FIRMWARE_AUDIT_H
