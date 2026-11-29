#include "firmware_audit/firmware_audit.h"

#include <algorithm>
#include <limits>
#include <unordered_set>
#include <utility>

namespace firmware_audit {
namespace {

constexpr std::uint64_t kSmbiosEntryPointSize = 24ULL;
constexpr std::uint64_t kSmbiosStructureHeaderSize = 4ULL;
constexpr std::uint64_t kMcfgHeaderSize = 36ULL;
constexpr std::uint64_t kMcfgReservedSize = 8ULL;
constexpr std::uint64_t kMcfgFirstEntryOffset = 44ULL;
constexpr std::uint64_t kMcfgEntrySize = 16ULL;
constexpr std::uint64_t kFacsMinimumLength = 64ULL;
constexpr std::uint64_t kFacsWakingVectorOffset = 12ULL;
constexpr std::uint64_t kFacsXFirmwareWakingVectorOffset = 24ULL;
constexpr std::uint64_t kWakingVectorAlignment = 16ULL;

struct ByteRange {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
};

struct TypedRange {
  ByteRange range;
  EfiMemoryType type;
  std::uint64_t original_index = 0;
};

struct NamedRange {
  std::string name;
  ByteRange range;
};

std::uint16_t ReadLe16(const std::uint8_t* data) {
  std::uint32_t value = static_cast<std::uint32_t>(data[0]);
  value |= static_cast<std::uint32_t>(data[1]) << 8U;
  return static_cast<std::uint16_t>(value);
}

std::uint32_t ReadLe32(const std::uint8_t* data) {
  std::uint32_t value = 0;
  value |= static_cast<std::uint32_t>(data[0]);
  value |= static_cast<std::uint32_t>(data[1]) << 8U;
  value |= static_cast<std::uint32_t>(data[2]) << 16U;
  value |= static_cast<std::uint32_t>(data[3]) << 24U;
  return value;
}

std::uint64_t ReadLe64(const std::uint8_t* data) {
  std::uint64_t value = 0;
  value |= static_cast<std::uint64_t>(data[0]);
  value |= static_cast<std::uint64_t>(data[1]) << 8U;
  value |= static_cast<std::uint64_t>(data[2]) << 16U;
  value |= static_cast<std::uint64_t>(data[3]) << 24U;
  value |= static_cast<std::uint64_t>(data[4]) << 32U;
  value |= static_cast<std::uint64_t>(data[5]) << 40U;
  value |= static_cast<std::uint64_t>(data[6]) << 48U;
  value |= static_cast<std::uint64_t>(data[7]) << 56U;
  return value;
}

bool HasSignature(const std::uint8_t* data, const char* signature) {
  return data[0] == static_cast<std::uint8_t>(signature[0]) &&
         data[1] == static_cast<std::uint8_t>(signature[1]) &&
         data[2] == static_cast<std::uint8_t>(signature[2]) &&
         data[3] == static_cast<std::uint8_t>(signature[3]);
}

std::uint8_t ByteSum(const std::uint8_t* data, std::uint64_t length) {
  std::uint32_t sum = 0;
  for (std::uint64_t i = 0; i < length; ++i) {
    sum += static_cast<std::uint32_t>(data[static_cast<std::size_t>(i)]);
  }
  return static_cast<std::uint8_t>(sum & 0xFFU);
}

bool IsAllZero(const std::uint8_t* data, std::uint64_t length) {
  for (std::uint64_t i = 0; i < length; ++i) {
    if (data[static_cast<std::size_t>(i)] != 0U) {
      return false;
    }
  }
  return true;
}

bool MakeRange(std::uint64_t begin, std::uint64_t length, ByteRange* range) {
  if (range == nullptr) {
    return false;
  }
  if (length == 0U) {
    range->begin = begin;
    range->end = begin;
    return true;
  }
  if (begin > std::numeric_limits<std::uint64_t>::max() - length) {
    return false;
  }
  range->begin = begin;
  range->end = begin + length;
  return true;
}

bool RangesOverlap(const ByteRange& left, const ByteRange& right) {
  return left.begin < right.end && right.begin < left.end;
}

bool RangeContainsPoint(const ByteRange& range, std::uint64_t point) {
  return point >= range.begin && point < range.end;
}

bool IsProtectedFirmwareMemory(EfiMemoryType type) {
  return type == EfiMemoryType::ACPIReclaimMemory ||
         type == EfiMemoryType::ACPIMemoryNVS ||
         type == EfiMemoryType::RuntimeServicesData;
}

bool IsMcfgWindowMemory(EfiMemoryType type) {
  return type == EfiMemoryType::MemoryMappedIO ||
         type == EfiMemoryType::Reserved;
}

bool IsExecutableWakingMemory(EfiMemoryType type) {
  return type == EfiMemoryType::LoaderCode ||
         type == EfiMemoryType::BootServicesCode ||
         type == EfiMemoryType::RuntimeServicesCode;
}

bool FullyCoveredBy(
    const std::vector<TypedRange>& ranges, const ByteRange& target,
    bool (*allowed)(EfiMemoryType)) {
  if (target.begin == target.end) {
    return true;
  }
  std::uint64_t cursor = target.begin;
  for (const TypedRange& candidate : ranges) {
    if (candidate.range.end <= cursor) {
      continue;
    }
    if (candidate.range.begin > cursor) {
      return false;
    }
    if (!allowed(candidate.type)) {
      return false;
    }
    if (candidate.range.end > cursor) {
      cursor = candidate.range.end;
      if (cursor >= target.end) {
        return true;
      }
    }
  }
  return false;
}

bool OverlapsAnyNamedRange(
    const ByteRange& range, const std::vector<NamedRange>& protected_ranges) {
  for (const NamedRange& candidate : protected_ranges) {
    if (RangesOverlap(range, candidate.range)) {
      return true;
    }
  }
  return false;
}

const TypedRange* FindContainingRange(
    const std::vector<TypedRange>& ranges, std::uint64_t address) {
  for (const TypedRange& candidate : ranges) {
    if (RangeContainsPoint(candidate.range, address)) {
      return &candidate;
    }
  }
  return nullptr;
}

class Auditor {
 public:
  explicit Auditor(const FirmwareAuditInput& input) : input_(input) {}

  AuditResult Run() {
    AuditSmramRegions();
    AuditMemoryMap();
    AuditSmbios();
    AuditMcfg();
    AuditFacs();
    AuditCrossTableIsolation();
    return std::move(result_);
  }

 private:
  struct SmbiosAuditState {
    ByteRange entry_range;
    bool entry_range_valid = false;
    ByteRange table_range;
    bool table_range_valid = false;
  };

  struct McfgWindow {
    ByteRange range;
    bool range_valid = false;
    std::uint16_t segment = 0;
    std::uint8_t start_bus = 0;
    std::uint8_t end_bus = 0;
    bool bus_range_valid = false;
  };

  struct McfgAuditState {
    ByteRange table_range;
    bool table_range_valid = false;
    std::vector<McfgWindow> windows;
  };

  struct FacsAuditState {
    ByteRange table_range;
    bool table_range_valid = false;
  };

  struct NamedTable {
    std::string name;
    ByteRange range;
  };

  void AddIssue(AuditCode code, std::string message) {
    result_.issues.push_back(AuditIssue{code, std::move(message)});
  }

  void AuditSmramRegions() {
    for (std::size_t i = 0; i < input_.smram_tseg_regions.size(); ++i) {
      const SmramRegion& region = input_.smram_tseg_regions[i];
      ByteRange range;
      if (region.length == 0U ||
          !MakeRange(region.physical_start, region.length, &range)) {
        AddIssue(AuditCode::SmramRegionOverflow,
                 "SMRAM/TSEG region has an empty or overflowing address range");
        continue;
      }
      const char* kind =
          region.kind == SmramRegionKind::Tseg ? "TSEG" : "SMRAM";
      smram_ranges_.push_back(NamedRange{kind, range});
    }
  }

  void AuditMemoryMap() {
    std::vector<TypedRange> ranges;
    ranges.reserve(input_.memory_map.size());

    for (std::size_t i = 0; i < input_.memory_map.size(); ++i) {
      const MemoryDescriptor& descriptor = input_.memory_map[i];
      const std::uint32_t raw_type =
          static_cast<std::uint32_t>(descriptor.type);
      if (!IsKnownEfiMemoryType(raw_type)) {
        AddIssue(AuditCode::MemoryMapDescriptorUnknownType,
                 "UEFI memory descriptor " + std::to_string(i) +
                     " has an unsupported memory type");
      }
      if (descriptor.number_of_pages == 0U) {
        AddIssue(AuditCode::MemoryMapDescriptorZeroPages,
                 "UEFI memory descriptor " + std::to_string(i) +
                     " has zero pages");
        continue;
      }
      if (descriptor.number_of_pages >
          std::numeric_limits<std::uint64_t>::max() / kUefiPageSize) {
        AddIssue(AuditCode::MemoryMapDescriptorOverflow,
                 "UEFI memory descriptor " + std::to_string(i) +
                     " page count overflows its byte length");
        continue;
      }
      const std::uint64_t length =
          descriptor.number_of_pages * kUefiPageSize;
      ByteRange range;
      if (!MakeRange(descriptor.physical_start, length, &range)) {
        AddIssue(AuditCode::MemoryMapDescriptorOverflow,
                 "UEFI memory descriptor " + std::to_string(i) +
                     " physical range wraps the 64-bit address space");
        continue;
      }
      ranges.push_back(TypedRange{range, descriptor.type,
                                  static_cast<std::uint64_t>(i)});
    }

    std::sort(
        ranges.begin(), ranges.end(),
        [](const TypedRange& left, const TypedRange& right) {
          if (left.range.begin != right.range.begin) {
            return left.range.begin < right.range.begin;
          }
          if (left.range.end != right.range.end) {
            return left.range.end < right.range.end;
          }
          return left.original_index < right.original_index;
        });

    std::uint64_t furthest_end = 0;
    bool have_furthest = false;
    for (const TypedRange& range : ranges) {
      if (have_furthest && range.range.begin < furthest_end) {
        AddIssue(AuditCode::MemoryMapDescriptorOverlap,
                 "UEFI memory descriptors describe overlapping physical ranges");
      }
      if (!have_furthest || range.range.end > furthest_end) {
        furthest_end = range.range.end;
        have_furthest = true;
      }
    }

    map_ranges_ = std::move(ranges);
  }

  void AuditSmbios() {
    const Smbios3Snapshot& smbios = input_.smbios3;
    const std::uint8_t* entry = smbios.entry_point.data();

    if (!HasSignature(entry, "_SM3_")) {
      AddIssue(AuditCode::SmbiosEntrySignature,
               "SMBIOS entry point does not start with _SM3_");
    }
    if (entry[5] != static_cast<std::uint8_t>(kSmbiosEntryPointSize)) {
      AddIssue(AuditCode::SmbiosEntryLength,
               "SMBIOS 3.x entry point length is not 0x18");
    }
    if (entry[6] != 3U) {
      AddIssue(AuditCode::SmbiosEntryVersion,
               "SMBIOS entry point major version is not 3");
    }
    if (ByteSum(entry, kSmbiosEntryPointSize) != 0U) {
      AddIssue(AuditCode::SmbiosEntryChecksum,
               "SMBIOS entry point 24-byte checksum is invalid");
    }

    if (MakeRange(smbios.entry_point_address, kSmbiosEntryPointSize,
                  &smbios_state_.entry_range)) {
      smbios_state_.entry_range_valid = true;
      AuditProtectedTableRange(smbios_state_.entry_range,
                               "SMBIOS entry point",
                               AuditCode::SmbiosEntryPlacementInvalid);
    } else {
      AddIssue(AuditCode::AddressOverflow,
               "SMBIOS entry point physical range wraps the address space");
    }

    const std::uint32_t table_max_size = ReadLe32(entry + 12);
    const std::uint64_t table_address = ReadLe64(entry + 16);
    if (table_max_size == 0U) {
      AddIssue(AuditCode::SmbiosTableSizeInvalid,
               "SMBIOS structure table maximum size is zero");
    } else if (MakeRange(table_address, table_max_size,
                         &smbios_state_.table_range)) {
      smbios_state_.table_range_valid = true;
      AuditProtectedTableRange(smbios_state_.table_range,
                               "SMBIOS structure table",
                               AuditCode::SmbiosTablePlacementInvalid);
    } else {
      AddIssue(AuditCode::AddressOverflow,
               "SMBIOS structure table physical range wraps the address space");
    }

    if (table_max_size == 0U) {
      return;
    }
    if (static_cast<std::uint64_t>(smbios.structure_table.size()) <
        table_max_size) {
      AddIssue(AuditCode::SmbiosTableBufferTooSmall,
               "SMBIOS structure table snapshot does not cover the declared "
               "maximum size");
      return;
    }
    AuditSmbiosStructures(smbios.structure_table, table_max_size);
  }

  void AuditSmbiosStructures(const std::vector<std::uint8_t>& bytes,
                             std::uint32_t table_max_size) {
    const std::uint64_t limit = table_max_size;
    std::uint64_t offset = 0;
    std::unordered_set<std::uint16_t> handles;
    bool end_of_table_seen = false;

    while (offset < limit) {
      if (limit - offset < kSmbiosStructureHeaderSize) {
        AddIssue(AuditCode::SmbiosStructureTruncated,
                 "SMBIOS structure header is truncated at the table boundary");
        break;
      }

      const std::size_t index = static_cast<std::size_t>(offset);
      const std::uint8_t type = bytes[index];
      const std::uint8_t length = bytes[index + 1U];
      const std::uint16_t handle = ReadLe16(&bytes[index + 2U]);

      if (!handles.insert(handle).second) {
        AddIssue(AuditCode::SmbiosDuplicateHandle,
                 "SMBIOS structure handle is duplicated");
      }
      if (length < kSmbiosStructureHeaderSize) {
        AddIssue(AuditCode::SmbiosStructureLengthInvalid,
                 "SMBIOS structure length is smaller than its 4-byte header");
        break;
      }

      const std::uint64_t fixed_end =
          offset + static_cast<std::uint64_t>(length);
      if (fixed_end > limit) {
        AddIssue(AuditCode::SmbiosStructureTruncated,
                 "SMBIOS structure fixed area crosses the table boundary");
        break;
      }

      std::uint64_t terminator = fixed_end;
      bool strings_terminated = false;
      while (terminator < limit - 1U) {
        if (bytes[static_cast<std::size_t>(terminator)] == 0U &&
            bytes[static_cast<std::size_t>(terminator + 1U)] == 0U) {
          strings_terminated = true;
          break;
        }
        ++terminator;
      }

      if (!strings_terminated) {
        AddIssue(AuditCode::SmbiosStringUnterminated,
                 "SMBIOS structure string set is not terminated by two NUL "
                 "bytes before the table boundary");
        break;
      }

      if (type == 127U) {
        end_of_table_seen = true;
        break;
      }
      offset = terminator + 2U;
    }

    if (!end_of_table_seen) {
      AddIssue(AuditCode::SmbiosEndOfTableMissing,
               "SMBIOS structure table has no Type 127 End-of-Table marker");
    }
  }

  void AuditProtectedTableRange(const ByteRange& range, const char* table_name,
                                AuditCode placement_code) {
    if (!FullyCoveredBy(map_ranges_, range, IsProtectedFirmwareMemory)) {
      AddIssue(placement_code,
               std::string(table_name) +
                   " is not fully covered by protected firmware memory");
    }
    if (OverlapsAnyNamedRange(range, smram_ranges_)) {
      AddIssue(placement_code,
               std::string(table_name) + " overlaps an SMRAM/TSEG region");
    }
  }

  void AuditMcfg() {
    const AcpiTableSnapshot& mcfg = input_.mcfg;
    const std::vector<std::uint8_t>& bytes = mcfg.bytes;

    if (bytes.size() < 4U) {
      AddIssue(AuditCode::McfgSignature,
               "MCFG snapshot is too short to contain a signature");
      return;
    }
    if (!HasSignature(bytes.data(), "MCFG")) {
      AddIssue(AuditCode::McfgSignature, "MCFG table signature is invalid");
    }
    if (bytes.size() < 8U) {
      AddIssue(AuditCode::McfgLengthInvalid,
               "MCFG snapshot is too short to contain a length");
      return;
    }

    const std::uint32_t length = ReadLe32(bytes.data() + 4U);
    if (length < kMcfgFirstEntryOffset ||
        static_cast<std::uint64_t>(bytes.size()) < length) {
      AddIssue(AuditCode::McfgLengthInvalid,
               "MCFG length is below 44 bytes or exceeds the snapshot");
      AuditAcpiTablePlacement(mcfg.physical_address, length,
                              "MCFG table",
                              AuditCode::McfgTablePlacementInvalid);
      return;
    }

    AuditAcpiTablePlacement(mcfg.physical_address, length, "MCFG table",
                            AuditCode::McfgTablePlacementInvalid);

    if (MakeRange(mcfg.physical_address, length, &mcfg_state_.table_range)) {
      mcfg_state_.table_range_valid = true;
    } else {
      AddIssue(AuditCode::AddressOverflow,
               "MCFG table physical range wraps the address space");
    }

    if (ByteSum(bytes.data(), length) != 0U) {
      AddIssue(AuditCode::McfgChecksum, "MCFG table byte checksum is invalid");
    }
    if (length < kMcfgHeaderSize + kMcfgReservedSize) {
      AddIssue(AuditCode::McfgLengthInvalid,
               "MCFG table does not contain its 8-byte reserved field");
      return;
    }
    if (!IsAllZero(bytes.data() + kMcfgHeaderSize, kMcfgReservedSize)) {
      AddIssue(AuditCode::McfgReservedNonZero,
               "MCFG reserved header field is not zero");
    }

    const std::uint64_t payload = static_cast<std::uint64_t>(length) -
                                  kMcfgFirstEntryOffset;
    if (payload % kMcfgEntrySize != 0U) {
      AddIssue(AuditCode::McfgEntryLayoutInvalid,
               "MCFG length is not 44 bytes plus an integral number of "
               "16-byte allocation entries");
    }

    const std::uint64_t entry_count = payload / kMcfgEntrySize;
    mcfg_state_.windows.reserve(static_cast<std::size_t>(entry_count));
    for (std::uint64_t i = 0; i < entry_count; ++i) {
      const std::uint64_t offset =
          kMcfgFirstEntryOffset + i * kMcfgEntrySize;
      const std::uint8_t* entry = bytes.data() + static_cast<std::size_t>(offset);

      McfgWindow window;
      const std::uint64_t base = ReadLe64(entry);
      window.segment = ReadLe16(entry + 8U);
      window.start_bus = entry[10U];
      window.end_bus = entry[11U];

      const std::uint32_t reserved = ReadLe32(entry + 12U);
      if (reserved != 0U) {
        AddIssue(AuditCode::McfgEntryReservedNonZero,
                 "MCFG allocation entry reserved field is not zero");
      }
      if (window.start_bus > window.end_bus) {
        AddIssue(AuditCode::McfgBusOrderInvalid,
                 "MCFG allocation entry has start_bus greater than end_bus");
      } else {
        window.bus_range_valid = true;
        const std::uint64_t bus_count =
            static_cast<std::uint64_t>(window.end_bus) -
            static_cast<std::uint64_t>(window.start_bus) + 1U;
        if (bus_count >
            std::numeric_limits<std::uint64_t>::max() /
                kMcfgWindowAlignment) {
          AddIssue(
              AuditCode::McfgWindowOverflow,
              "MCFG allocation entry bus count overflows its window length");
        } else {
          const std::uint64_t window_length =
              bus_count * kMcfgWindowAlignment;
          if (MakeRange(base, window_length, &window.range)) {
            window.range_valid = true;
          } else {
            AddIssue(AuditCode::McfgWindowOverflow,
                     "MCFG allocation entry physical window wraps the address "
                     "space");
          }
        }
      }
      if (base % kMcfgWindowAlignment != 0U) {
        AddIssue(AuditCode::McfgBaseAlignment,
                 "MCFG allocation entry base address is not 1 MiB aligned");
      }

      if (window.range_valid &&
          !FullyCoveredBy(map_ranges_, window.range, IsMcfgWindowMemory)) {
        AddIssue(AuditCode::McfgWindowPlacementInvalid,
                 "MCFG allocation entry is not fully covered by "
                 "EfiMemoryMappedIO or EfiReservedMemoryType");
      }
      mcfg_state_.windows.push_back(window);
    }

    AuditMcfgGeometry(mcfg_state_.windows);
  }

  void AuditMcfgGeometry(const std::vector<McfgWindow>& windows) {
    for (std::size_t i = 0; i < windows.size(); ++i) {
      for (std::size_t j = i + 1U; j < windows.size(); ++j) {
        const McfgWindow& left = windows[i];
        const McfgWindow& right = windows[j];
        if (left.segment == right.segment && left.bus_range_valid &&
            right.bus_range_valid && left.start_bus <= right.end_bus &&
            right.start_bus <= left.end_bus) {
          AddIssue(AuditCode::McfgBusRangeOverlap,
                   "MCFG allocation entries overlap within the same PCI "
                   "segment group");
        }
        if (left.range_valid && right.range_valid &&
            RangesOverlap(left.range, right.range)) {
          AddIssue(AuditCode::McfgPhysicalWindowOverlap,
                   "MCFG allocation entries have overlapping physical windows");
        }
      }
    }
  }

  void AuditFacs() {
    const AcpiTableSnapshot& facs = input_.facs;
    const std::vector<std::uint8_t>& bytes = facs.bytes;

    if (bytes.size() < 4U) {
      AddIssue(AuditCode::FacsSignature,
               "FACS snapshot is too short to contain a signature");
      return;
    }
    if (!HasSignature(bytes.data(), "FACS")) {
      AddIssue(AuditCode::FacsSignature, "FACS signature is invalid");
    }
    if (bytes.size() < 8U) {
      AddIssue(AuditCode::FacsLengthInvalid,
               "FACS snapshot is too short to contain a length");
      return;
    }

    const std::uint32_t length = ReadLe32(bytes.data() + 4U);
    if (length < kFacsMinimumLength ||
        static_cast<std::uint64_t>(bytes.size()) < length) {
      AddIssue(AuditCode::FacsLengthInvalid,
               "FACS length is below 64 bytes or exceeds the snapshot");
      AuditAcpiTablePlacement(facs.physical_address, length, "FACS table",
                              AuditCode::FacsTablePlacementInvalid);
      return;
    }

    AuditAcpiTablePlacement(facs.physical_address, length, "FACS table",
                            AuditCode::FacsTablePlacementInvalid);
    if (MakeRange(facs.physical_address, length, &facs_state_.table_range)) {
      facs_state_.table_range_valid = true;
    } else {
      AddIssue(AuditCode::AddressOverflow,
               "FACS table physical range wraps the address space");
    }

    const std::uint32_t waking_vector =
        ReadLe32(bytes.data() + kFacsWakingVectorOffset);
    const std::uint64_t x_waking_vector =
        ReadLe64(bytes.data() + kFacsXFirmwareWakingVectorOffset);

    if (waking_vector != 0U && x_waking_vector != 0U) {
      AddIssue(AuditCode::FacsWakeAmbiguous,
               "FACS has both 32-bit and 64-bit firmware waking vectors set");
    }
    if (waking_vector != 0U) {
      AuditFacsWakingVector(static_cast<std::uint64_t>(waking_vector),
                            "32-bit");
    }
    if (x_waking_vector != 0U) {
      AuditFacsWakingVector(x_waking_vector, "64-bit");
    }
  }

  void AuditFacsWakingVector(std::uint64_t vector, const char* width) {
    const std::string label =
        std::string("FACS ") + width + " firmware waking vector";
    if ((vector & (kWakingVectorAlignment - 1U)) != 0U) {
      AddIssue(AuditCode::FacsWakeUnaligned,
               label + " is not 16-byte aligned");
    }

    bool in_smram = false;
    for (const NamedRange& region : smram_ranges_) {
      if (RangeContainsPoint(region.range, vector)) {
        in_smram = true;
        break;
      }
    }
    if (in_smram) {
      AddIssue(AuditCode::FacsWakeSmram,
               label + " points into an SMRAM/TSEG protected region");
    }

    const TypedRange* containing = FindContainingRange(map_ranges_, vector);
    if (containing == nullptr) {
      AddIssue(AuditCode::FacsWakeUnmapped,
               label + " points to unmapped physical memory");
      return;
    }

    const EfiMemoryType type = containing->type;
    if (!IsExecutableWakingMemory(type)) {
      AddIssue(AuditCode::FacsWakeIllegalMemory,
               label + " points to non-executable UEFI memory type " +
                   std::string(EfiMemoryTypeName(type)));
    }
  }

  void AuditAcpiTablePlacement(std::uint64_t address, std::uint32_t length,
                               const char* table_name, AuditCode code) {
    ByteRange range;
    if (length == 0U) {
      return;
    }
    if (!MakeRange(address, length, &range)) {
      AddIssue(AuditCode::AddressOverflow,
               std::string(table_name) + " physical range wraps the address "
               "space");
      return;
    }
    AuditProtectedTableRange(range, table_name, code);
  }

  void AuditCrossTableIsolation() {
    std::vector<NamedTable> tables;
    if (smbios_state_.entry_range_valid) {
      tables.push_back(
          NamedTable{"SMBIOS entry point", smbios_state_.entry_range});
    }
    if (smbios_state_.table_range_valid) {
      tables.push_back(
          NamedTable{"SMBIOS structure table", smbios_state_.table_range});
    }
    if (mcfg_state_.table_range_valid) {
      tables.push_back(NamedTable{"MCFG table", mcfg_state_.table_range});
    }
    if (facs_state_.table_range_valid) {
      tables.push_back(NamedTable{"FACS table", facs_state_.table_range});
    }

    for (std::size_t i = 0; i < tables.size(); ++i) {
      for (std::size_t j = i + 1U; j < tables.size(); ++j) {
        if (RangesOverlap(tables[i].range, tables[j].range)) {
          AddIssue(AuditCode::FirmwareTableOverlap,
                   tables[i].name + " overlaps " + tables[j].name);
        }
      }
    }

    for (const McfgWindow& window : mcfg_state_.windows) {
      if (!window.range_valid) {
        continue;
      }
      for (const NamedTable& table : tables) {
        if (RangesOverlap(window.range, table.range)) {
          AddIssue(AuditCode::McfgWindowAliasesMemory,
                   "MCFG physical window overlaps " + table.name);
        }
      }
      for (const TypedRange& descriptor : map_ranges_) {
        if (descriptor.type == EfiMemoryType::ConventionalMemory &&
            RangesOverlap(window.range, descriptor.range)) {
          AddIssue(AuditCode::McfgWindowAliasesMemory,
                   "MCFG physical window overlaps EfiConventionalMemory");
        }
      }
      for (const NamedRange& region : smram_ranges_) {
        if (RangesOverlap(window.range, region.range)) {
          AddIssue(AuditCode::McfgWindowAliasesMemory,
                   "MCFG physical window overlaps " + region.name);
        }
      }
    }
  }

  const FirmwareAuditInput& input_;
  AuditResult result_;
  std::vector<TypedRange> map_ranges_;
  std::vector<NamedRange> smram_ranges_;
  SmbiosAuditState smbios_state_;
  McfgAuditState mcfg_state_;
  FacsAuditState facs_state_;
};

}  // namespace

const char* EfiMemoryTypeName(EfiMemoryType type) noexcept {
  switch (type) {
    case EfiMemoryType::Reserved:
      return "EfiReservedMemoryType";
    case EfiMemoryType::LoaderCode:
      return "EfiLoaderCode";
    case EfiMemoryType::LoaderData:
      return "EfiLoaderData";
    case EfiMemoryType::BootServicesCode:
      return "EfiBootServicesCode";
    case EfiMemoryType::BootServicesData:
      return "EfiBootServicesData";
    case EfiMemoryType::RuntimeServicesCode:
      return "EfiRuntimeServicesCode";
    case EfiMemoryType::RuntimeServicesData:
      return "EfiRuntimeServicesData";
    case EfiMemoryType::ConventionalMemory:
      return "EfiConventionalMemory";
    case EfiMemoryType::UnusableMemory:
      return "EfiUnusableMemory";
    case EfiMemoryType::ACPIReclaimMemory:
      return "EfiACPIReclaimMemory";
    case EfiMemoryType::ACPIMemoryNVS:
      return "EfiACPIMemoryNVS";
    case EfiMemoryType::MemoryMappedIO:
      return "EfiMemoryMappedIO";
    case EfiMemoryType::MemoryMappedIOPortSpace:
      return "EfiMemoryMappedIOPortSpace";
    case EfiMemoryType::PalCode:
      return "EfiPalCode";
    case EfiMemoryType::PersistentMemory:
      return "EfiPersistentMemory";
    case EfiMemoryType::UnacceptedMemory:
      return "EfiUnacceptedMemoryType";
    case EfiMemoryType::MaxMemoryType:
      return "EfiMaxMemoryType";
  }
  return "UnknownEfiMemoryType";
}

bool IsKnownEfiMemoryType(std::uint32_t type) noexcept {
  return type <= static_cast<std::uint32_t>(EfiMemoryType::UnacceptedMemory);
}

MemoryMapParseResult ParseUefiMemoryMap(const UefiMemoryMapBuffer& buffer) {
  MemoryMapParseResult result;
  if (buffer.descriptor_size < 40U) {
    result.errors.push_back(
        "UEFI memory descriptor size is smaller than 40 bytes");
    return result;
  }

  if (buffer.bytes.empty()) {
    result.errors.push_back("UEFI memory map buffer is empty");
    return result;
  }

  std::uint64_t descriptor_count = buffer.descriptor_count;
  if (descriptor_count == 0U) {
    const std::uint64_t buffer_size =
        static_cast<std::uint64_t>(buffer.bytes.size());
    const std::uint64_t size = static_cast<std::uint64_t>(buffer.descriptor_size);
    if (buffer_size % size != 0U) {
      result.errors.push_back(
          "UEFI memory map size is not a multiple of descriptor size");
      return result;
    }
    descriptor_count = buffer_size / size;
  }

  if (descriptor_count > std::numeric_limits<std::uint64_t>::max() /
                             static_cast<std::uint64_t>(buffer.descriptor_size)) {
    result.errors.push_back("UEFI memory descriptor count overflows");
    return result;
  }
  const std::uint64_t required_size =
      descriptor_count * static_cast<std::uint64_t>(buffer.descriptor_size);
  if (required_size > static_cast<std::uint64_t>(buffer.bytes.size())) {
    result.errors.push_back(
        "UEFI memory map buffer is shorter than descriptor_count permits");
    return result;
  }

  result.descriptors.reserve(static_cast<std::size_t>(descriptor_count));
  for (std::uint64_t i = 0; i < descriptor_count; ++i) {
    const std::uint64_t offset =
        i * static_cast<std::uint64_t>(buffer.descriptor_size);
    const std::uint8_t* descriptor =
        buffer.bytes.data() + static_cast<std::size_t>(offset);
    const std::uint32_t raw_type = ReadLe32(descriptor);
    const EfiMemoryType type = static_cast<EfiMemoryType>(raw_type);
    if (!IsKnownEfiMemoryType(raw_type)) {
      result.errors.push_back(
          "UEFI memory descriptor " + std::to_string(i) +
          " has an unsupported memory type");
    }
    result.descriptors.push_back(MemoryDescriptor{
        type, ReadLe64(descriptor + 8U), ReadLe64(descriptor + 24U)});
  }
  return result;
}

AuditResult AuditFirmware(const FirmwareAuditInput& input) {
  Auditor auditor(input);
  return auditor.Run();
}

}  // namespace firmware_audit
