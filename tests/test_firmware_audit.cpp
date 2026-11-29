#include "firmware_audit/firmware_audit.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using firmware_audit::AuditCode;
using firmware_audit::AuditResult;
using firmware_audit::EfiMemoryType;
using firmware_audit::FirmwareAuditInput;
using firmware_audit::MemoryDescriptor;

struct McfgEntrySpec {
  std::uint64_t base_address = 0;
  std::uint16_t segment_group = 0;
  std::uint8_t start_bus = 0;
  std::uint8_t end_bus = 0;
  std::uint32_t reserved = 0;
};

constexpr std::uint64_t kSmbiosEntryAddress = 0x01000000ULL;
constexpr std::uint64_t kSmbiosTableAddress = 0x01000080ULL;
constexpr std::uint64_t kMcfgAddress = 0x01000100ULL;
constexpr std::uint64_t kFacsAddress = 0x01100000ULL;
constexpr std::uint64_t kWakingVectorAddress = 0x00100000ULL;
constexpr std::uint64_t kSmramAddress = 0x02000000ULL;
constexpr std::uint64_t kMmioAddress = 0x10000000ULL;

void PutLe16(std::uint8_t* data, std::uint16_t value) {
  data[0] = static_cast<std::uint8_t>(value & 0xFFU);
  data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void PutLe32(std::uint8_t* data, std::uint32_t value) {
  data[0] = static_cast<std::uint8_t>(value & 0xFFU);
  data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
  data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void PutLe64(std::uint8_t* data, std::uint64_t value) {
  for (std::uint32_t i = 0U; i < 8U; ++i) {
    data[i] = static_cast<std::uint8_t>((value >> (i * 8U)) & 0xFFU);
  }
}

void PutSignature(std::uint8_t* data, const char* signature) {
  for (std::uint32_t i = 0U; i < 4U; ++i) {
    data[i] = static_cast<std::uint8_t>(signature[i]);
  }
}

void SetChecksum(std::uint8_t* data, std::size_t length,
                 std::uint32_t checksum_offset) {
  data[checksum_offset] = 0U;
  std::uint32_t sum = 0U;
  for (std::size_t i = 0U; i < length; ++i) {
    sum += static_cast<std::uint32_t>(data[i]);
  }
  const std::uint8_t checksum =
      static_cast<std::uint8_t>((0x100U - (sum & 0xFFU)) & 0xFFU);
  data[checksum_offset] = checksum;
}

std::array<std::uint8_t, 24> MakeSmbiosEntry(std::uint64_t table_address,
                                             std::uint32_t table_max_size) {
  std::array<std::uint8_t, 24> entry{};
  PutSignature(entry.data(), "_SM3_");
  entry[5] = 24U;
  entry[6] = 3U;
  entry[10] = 1U;
  PutLe32(entry.data() + 12U, table_max_size);
  PutLe64(entry.data() + 16U, table_address);
  SetChecksum(entry.data(), entry.size(), 4U);
  return entry;
}

void AppendStructure(std::vector<std::uint8_t>* table, std::uint8_t type,
                     std::uint8_t length, std::uint16_t handle) {
  table->push_back(type);
  table->push_back(length);
  table->push_back(static_cast<std::uint8_t>(handle & 0xFFU));
  table->push_back(static_cast<std::uint8_t>((handle >> 8U) & 0xFFU));
  for (std::uint8_t i = 4U; i < length; ++i) {
    table->push_back(0U);
  }
  table->push_back(0U);
  table->push_back(0U);
}

std::vector<std::uint8_t> MakeSmbiosTable() {
  std::vector<std::uint8_t> table;
  AppendStructure(&table, 0U, 4U, 0U);
  AppendStructure(&table, 1U, 4U, 1U);
  AppendStructure(&table, 127U, 4U, 2U);
  return table;
}

std::vector<std::uint8_t> MakeMcfgTable(
    const std::vector<McfgEntrySpec>& entries) {
  const std::uint32_t length =
      44U + static_cast<std::uint32_t>(entries.size()) * 16U;
  std::vector<std::uint8_t> table(static_cast<std::size_t>(length), 0U);
  PutSignature(table.data(), "MCFG");
  PutLe32(table.data() + 4U, length);
  table[8] = 1U;
  for (std::size_t i = 0U; i < entries.size(); ++i) {
    const std::size_t offset = 44U + i * 16U;
    PutLe64(table.data() + offset, entries[i].base_address);
    PutLe16(table.data() + offset + 8U, entries[i].segment_group);
    table[offset + 10U] = entries[i].start_bus;
    table[offset + 11U] = entries[i].end_bus;
    PutLe32(table.data() + offset + 12U, entries[i].reserved);
  }
  SetChecksum(table.data(), table.size(), 9U);
  return table;
}

std::vector<std::uint8_t> MakeFacs(std::uint32_t waking_vector,
                                   std::uint64_t x_waking_vector) {
  std::vector<std::uint8_t> table(64U, 0U);
  PutSignature(table.data(), "FACS");
  PutLe32(table.data() + 4U, 64U);
  PutLe32(table.data() + 12U, waking_vector);
  PutLe64(table.data() + 24U, x_waking_vector);
  table[32] = 2U;
  return table;
}

FirmwareAuditInput MakeValidInput() {
  FirmwareAuditInput input;

  const std::vector<std::uint8_t> smbios_table = MakeSmbiosTable();
  input.smbios3.entry_point = MakeSmbiosEntry(
      kSmbiosTableAddress, static_cast<std::uint32_t>(smbios_table.size()));
  input.smbios3.entry_point_address = kSmbiosEntryAddress;
  input.smbios3.structure_table = smbios_table;

  input.mcfg.physical_address = kMcfgAddress;
  input.mcfg.bytes = MakeMcfgTable(
      {McfgEntrySpec{kMmioAddress, 0U, 0U, 0U, 0U}});

  input.facs.physical_address = kFacsAddress;
  input.facs.bytes = MakeFacs(0U, kWakingVectorAddress);

  input.memory_map = {
      MemoryDescriptor{EfiMemoryType::ConventionalMemory, 0x00000000ULL,
                       256ULL},
      MemoryDescriptor{EfiMemoryType::RuntimeServicesCode, kWakingVectorAddress,
                       16ULL},
      MemoryDescriptor{EfiMemoryType::ACPIReclaimMemory, 0x01000000ULL, 16ULL},
      MemoryDescriptor{EfiMemoryType::ACPIMemoryNVS, 0x01100000ULL, 16ULL},
      MemoryDescriptor{EfiMemoryType::Reserved, kSmramAddress, 256ULL},
      MemoryDescriptor{EfiMemoryType::MemoryMappedIO, kMmioAddress, 512ULL},
  };

  input.smram_tseg_regions = {
      firmware_audit::SmramRegion{firmware_audit::SmramRegionKind::Smram,
                                   kSmramAddress, 0x00100000ULL}};
  return input;
}

bool ContainsCode(const AuditResult& result, AuditCode code) {
  for (const firmware_audit::AuditIssue& issue : result.issues) {
    if (issue.code == code) {
      return true;
    }
  }
  return false;
}

void Expect(bool condition, const char* label, int* failures) {
  if (!condition) {
    std::cerr << "FAIL: " << label << '\n';
    ++*failures;
  }
}

void TestLegalBaseline(int* failures) {
  const FirmwareAuditInput input = MakeValidInput();
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(result.ok(), "valid full isolation baseline passes", failures);
  Expect(result.issues.empty(), "valid baseline emits no issues", failures);
}

void TestSmbiosChecksum(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.smbios3.entry_point[11] ^= 1U;
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "SMBIOS checksum error is rejected", failures);
  Expect(ContainsCode(result, AuditCode::SmbiosEntryChecksum),
         "SMBIOS checksum issue is reported", failures);
}

void TestSmbiosMissingDoubleNul(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.smbios3.structure_table = {0U, 4U, 0U, 0U, 0U};
  input.smbios3.entry_point =
      MakeSmbiosEntry(kSmbiosTableAddress,
                      static_cast<std::uint32_t>(
                          input.smbios3.structure_table.size()));
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "SMBIOS missing double-NUL is rejected", failures);
  Expect(ContainsCode(result, AuditCode::SmbiosStringUnterminated),
         "SMBIOS missing double-NUL issue is reported", failures);
}

void TestSmbiosType127Truncated(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  std::vector<std::uint8_t> table;
  AppendStructure(&table, 0U, 4U, 0U);
  table.push_back(127U);
  table.push_back(8U);
  table.push_back(2U);
  table.push_back(0U);
  table.push_back(0U);
  table.push_back(0U);
  input.smbios3.structure_table = table;
  input.smbios3.entry_point = MakeSmbiosEntry(
      kSmbiosTableAddress, static_cast<std::uint32_t>(table.size()));
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "truncated Type 127 is rejected", failures);
  Expect(ContainsCode(result, AuditCode::SmbiosStructureTruncated),
         "truncated Type 127 issue is reported", failures);
  Expect(ContainsCode(result, AuditCode::SmbiosEndOfTableMissing),
         "missing usable Type 127 issue is reported", failures);
}

void TestSmbiosDuplicateHandle(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  std::vector<std::uint8_t> table;
  AppendStructure(&table, 0U, 4U, 7U);
  AppendStructure(&table, 1U, 4U, 7U);
  AppendStructure(&table, 127U, 4U, 8U);
  input.smbios3.structure_table = table;
  input.smbios3.entry_point = MakeSmbiosEntry(
      kSmbiosTableAddress, static_cast<std::uint32_t>(table.size()));
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "duplicate SMBIOS handle is rejected", failures);
  Expect(ContainsCode(result, AuditCode::SmbiosDuplicateHandle),
         "duplicate SMBIOS handle issue is reported", failures);
}

void TestSmbiosMultipleStrings(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  std::vector<std::uint8_t> table = {
      0U, 4U, 0U, 0U, static_cast<std::uint8_t>('A'), 0U,
      static_cast<std::uint8_t>('B'), 0U, 0U,
      127U, 4U, 2U, 0U, 0U, 0U};
  input.smbios3.structure_table = table;
  input.smbios3.entry_point = MakeSmbiosEntry(
      kSmbiosTableAddress, static_cast<std::uint32_t>(table.size()));
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(result.ok(), "SMBIOS string set with multiple strings passes",
         failures);
}

void TestSmbiosInConventionalMemory(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.smbios3.entry_point = MakeSmbiosEntry(
      0x00000100ULL, static_cast<std::uint32_t>(
                         input.smbios3.structure_table.size()));
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "SMBIOS table in conventional memory is rejected",
         failures);
  Expect(ContainsCode(result, AuditCode::SmbiosTablePlacementInvalid),
         "SMBIOS conventional placement issue is reported", failures);
}

void TestMcfgBusOverlap(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.mcfg.bytes = MakeMcfgTable(
      {McfgEntrySpec{kMmioAddress, 0U, 0U, 0U, 0U},
       McfgEntrySpec{kMmioAddress + 0x00100000ULL, 0U, 0U, 0U, 0U}});
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "overlapping MCFG bus ranges are rejected", failures);
  Expect(ContainsCode(result, AuditCode::McfgBusRangeOverlap),
         "MCFG bus overlap issue is reported", failures);
}

void TestMcfgPhysicalOverlap(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.mcfg.bytes = MakeMcfgTable(
      {McfgEntrySpec{kMmioAddress, 0U, 0U, 0U, 0U},
       McfgEntrySpec{kMmioAddress, 1U, 0U, 0U, 0U}});
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "overlapping MCFG physical windows are rejected",
         failures);
  Expect(ContainsCode(result, AuditCode::McfgPhysicalWindowOverlap),
         "MCFG physical overlap issue is reported", failures);
}

void TestMcfgOverConventionalMemory(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.mcfg.bytes = MakeMcfgTable(
      {McfgEntrySpec{0x00000000ULL, 0U, 0U, 1U, 0U}});
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "MCFG window crossing conventional memory is rejected",
         failures);
  Expect(ContainsCode(result, AuditCode::McfgWindowAliasesMemory),
         "MCFG conventional-memory alias issue is reported", failures);
}

void TestMcfgOverSmram(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.mcfg.bytes = MakeMcfgTable(
      {McfgEntrySpec{kSmramAddress - 0x00100000ULL, 0U, 0U, 1U, 0U}});
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "MCFG window crossing SMRAM is rejected", failures);
  Expect(ContainsCode(result, AuditCode::McfgWindowAliasesMemory),
         "MCFG SMRAM alias issue is reported", failures);
}

void TestMcfgChecksum(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.mcfg.bytes[10] ^= 1U;
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "MCFG checksum error is rejected", failures);
  Expect(ContainsCode(result, AuditCode::McfgChecksum),
         "MCFG checksum issue is reported", failures);
}

void TestFacsWakingVectorInSmram(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.facs.bytes = MakeFacs(0U, kSmramAddress);
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "FACS waking vector in SMRAM is rejected", failures);
  Expect(ContainsCode(result, AuditCode::FacsWakeSmram),
         "FACS SMRAM wake-vector issue is reported", failures);
}

void TestFacsUnalignedVector(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.facs.bytes = MakeFacs(0U, kWakingVectorAddress + 8U);
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "unaligned FACS waking vector is rejected", failures);
  Expect(ContainsCode(result, AuditCode::FacsWakeUnaligned),
         "FACS unaligned-vector issue is reported", failures);
}

void TestFacsWakingVectorInConventionalMemory(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.facs.bytes = MakeFacs(0U, 0x00001000ULL);
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(),
         "FACS waking vector in conventional memory is rejected", failures);
  Expect(ContainsCode(result, AuditCode::FacsWakeIllegalMemory),
         "FACS conventional-memory wake-vector issue is reported", failures);
}

void TestFacsConflictingVectors(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.facs.bytes = MakeFacs(
      static_cast<std::uint32_t>(kWakingVectorAddress),
      kWakingVectorAddress + 0x100ULL);
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "conflicting FACS waking vectors are rejected",
         failures);
  Expect(ContainsCode(result, AuditCode::FacsWakeAmbiguous),
         "FACS conflicting-vector issue is reported", failures);
}

void TestFacsUnmappedVector(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.facs.bytes = MakeFacs(0U, 0x30000000ULL);
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "unmapped FACS waking vector is rejected", failures);
  Expect(ContainsCode(result, AuditCode::FacsWakeUnmapped),
         "FACS unmapped-vector issue is reported", failures);
}

void TestMemoryMapOverlap(int* failures) {
  FirmwareAuditInput input = MakeValidInput();
  input.memory_map[1].physical_start = 0x00080000ULL;
  const AuditResult result = firmware_audit::AuditFirmware(input);
  Expect(!result.ok(), "overlapping UEFI memory descriptors are rejected",
         failures);
  Expect(ContainsCode(result, AuditCode::MemoryMapDescriptorOverlap),
         "UEFI memory-descriptor overlap issue is reported", failures);
}

void TestRawMemoryMapParser(int* failures) {
  std::vector<std::uint8_t> bytes(40U * 2U, 0U);
  PutLe32(bytes.data(), static_cast<std::uint32_t>(
                            EfiMemoryType::ConventionalMemory));
  PutLe64(bytes.data() + 8U, 0x00000000ULL);
  PutLe64(bytes.data() + 24U, 16ULL);

  std::uint8_t* second = bytes.data() + 40U;
  PutLe32(second, static_cast<std::uint32_t>(EfiMemoryType::MemoryMappedIO));
  PutLe64(second + 8U, kMmioAddress);
  PutLe64(second + 24U, 256ULL);

  firmware_audit::UefiMemoryMapBuffer buffer;
  buffer.descriptor_size = 40U;
  buffer.descriptor_count = 2U;
  buffer.bytes = bytes;
  const firmware_audit::MemoryMapParseResult parsed =
      firmware_audit::ParseUefiMemoryMap(buffer);
  Expect(parsed.ok(), "raw UEFI memory map parses", failures);
  Expect(parsed.descriptors.size() == 2U, "raw UEFI descriptor count matches",
         failures);
  Expect(parsed.descriptors[1].type == EfiMemoryType::MemoryMappedIO,
         "raw UEFI descriptor type is decoded", failures);
  Expect(parsed.descriptors[1].physical_start == kMmioAddress,
         "raw UEFI descriptor address is decoded", failures);
}

}  // namespace

int main() {
  int failures = 0;
  TestLegalBaseline(&failures);
  TestSmbiosChecksum(&failures);
  TestSmbiosMissingDoubleNul(&failures);
  TestSmbiosType127Truncated(&failures);
  TestSmbiosDuplicateHandle(&failures);
  TestSmbiosMultipleStrings(&failures);
  TestSmbiosInConventionalMemory(&failures);
  TestMcfgBusOverlap(&failures);
  TestMcfgPhysicalOverlap(&failures);
  TestMcfgOverConventionalMemory(&failures);
  TestMcfgOverSmram(&failures);
  TestMcfgChecksum(&failures);
  TestFacsWakingVectorInSmram(&failures);
  TestFacsUnalignedVector(&failures);
  TestFacsWakingVectorInConventionalMemory(&failures);
  TestFacsConflictingVectors(&failures);
  TestFacsUnmappedVector(&failures);
  TestMemoryMapOverlap(&failures);
  TestRawMemoryMapParser(&failures);

  if (failures != 0) {
    std::cerr << failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "all firmware audit tests passed\n";
  return 0;
}
