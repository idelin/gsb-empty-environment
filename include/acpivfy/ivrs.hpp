// acpivfy/ivrs.hpp - AMD-Vi IVRS table decoder and policy checks.
#pragma once

#include <cstddef>
#include <cstdint>

#include "endian.hpp"
#include "ranges.hpp"
#include "report.hpp"
#include "types.hpp"

namespace acpivfy {

inline constexpr std::size_t kIvrsPrefixSize = 48;
inline constexpr std::uint8_t kIvhdType10 = 0x10;
inline constexpr std::uint8_t kIvhdType11 = 0x11;
inline constexpr std::uint8_t kIvhdType40 = 0x40;
inline constexpr std::uint8_t kIvmdType20 = 0x20;
inline constexpr std::uint8_t kIvmdType21 = 0x21;
inline constexpr std::uint8_t kIvmdType22 = 0x22;

namespace detail {

inline std::uint16_t IvhdEntrySize(std::uint8_t type) {
    if (type <= 0x3FU) {
        return 4U;
    }
    if (type >= 0x40U && type <= 0x47U) {
        return 8U;
    }
    if (type == 0x48U) {
        return 16U;
    }
    if (type == 0xF0U) {
        return 4U;  // 4-byte pad.
    }
    return 0U;  // Unknown/reserved encoding.
}

inline std::size_t IvhdHeaderSize(std::uint8_t type) {
    switch (type) {
        case kIvhdType10:
            return 20U;
        case kIvhdType11:
            return 24U;
        case kIvhdType40:
            return 28U;
        default:
            return 0U;
    }
}

}  // namespace detail

inline bool ParseIvrs(const ByteView& table, IvrsTable& decoded,
                      Report& report) {
    if (!table.CheckRange(0, kIvrsPrefixSize, report, Code::kIvhdTruncated,
                          "IVRS prefix")) {
        return false;
    }
    decoded.iv_info = table.U32(36);
    decoded.efr_supported = (decoded.iv_info & 0x1U) != 0U;

    bool fatal = false;
    std::size_t offset = kIvrsPrefixSize;
    const std::size_t total = table.Size();
    while (offset < total) {
        if (!table.CheckRange(offset, 4, report, Code::kIvhdTruncated,
                              "IVRS block header")) {
            return false;
        }
        const std::uint8_t type = table.U8(offset);
        const std::uint16_t raw_length = table.U16(offset + 2);
        if (raw_length == 0U) {
            report.Error(Code::kIvrsZeroLength,
                         "IVRS block declares Length=0", offset + 2);
            return false;
        }
        const std::size_t block_length = static_cast<std::size_t>(raw_length);
        std::size_t next = 0;
        if (!CheckedAdd(offset, block_length, next) || next > total) {
            report.Error(Code::kIvhdEntryTruncated,
                         "IVRS block length overruns the table image",
                         offset + 2);
            return false;
        }

        if (type == kIvhdType10 || type == kIvhdType11 ||
            type == kIvhdType40) {
            const std::size_t header_size = detail::IvhdHeaderSize(type);
            if (block_length < header_size) {
                report.Error(Code::kIvhdTruncated,
                             "IVHD block is shorter than its fixed header",
                             offset);
                fatal = true;
                offset = next;
                continue;
            }
            IvrsIvhd ivhd;
            ivhd.type = type;
            ivhd.length = raw_length;
            ivhd.device_id = table.U16(offset + 4);
            ivhd.capability_offset = table.U16(offset + 6);
            ivhd.iommu_base = table.U64(offset + 8);
            ivhd.pci_segment = table.U16(offset + 16);
            ivhd.iommu_flags = table.U16(offset + 18);
            if (type == kIvhdType11 || type == kIvhdType40) {
                ivhd.iommu_efr = table.U32(offset + 20);
            }

            std::size_t cursor = offset + header_size;
            while (cursor < next) {
                if (!table.CheckRange(cursor, 1, report,
                                      Code::kIvhdEntryTruncated,
                                      "IVHD device entry")) {
                    return false;
                }
                const std::uint8_t entry_type = table.U8(cursor);
                const std::uint16_t entry_size =
                    detail::IvhdEntrySize(entry_type);
                if (entry_size == 0U) {
                    report.Error(Code::kIvhdBadEntryType,
                                 "Reserved/unknown IVHD device entry type",
                                 cursor);
                    fatal = true;
                    break;
                }
                if (static_cast<std::size_t>(entry_size) > next - cursor) {
                    report.Error(Code::kIvhdEntryTruncated,
                                 "IVHD device entry overruns its IVHD block",
                                 cursor);
                    return false;
                }
                IvhdEntry entry;
                entry.type = entry_type;
                entry.length = entry_size;
                entry.device_id = table.U16(cursor + 2);
                entry.raw_flags = table.U8(cursor + 1);
                ivhd.entries.push_back(std::move(entry));
                cursor += entry_size;
            }
            decoded.ivhd.push_back(std::move(ivhd));
        } else if (type == kIvmdType20 || type == kIvmdType21 ||
                   type == kIvmdType22) {
            if (block_length < 32U) {
                report.Error(Code::kIvmdTruncated,
                             "IVMD block is shorter than its 32-byte header",
                             offset);
                fatal = true;
            } else {
                IvrsIvmd ivmd;
                ivmd.type = type;
                ivmd.length = raw_length;
                ivmd.device_id = table.U16(offset + 4);
                ivmd.aux_data = table.U16(offset + 6);
                ivmd.reserved = table.U64(offset + 8);
                ivmd.base = table.U64(offset + 16);
                ivmd.memory_length = table.U64(offset + 24);
                if (ivmd.memory_length >
                        static_cast<std::uint64_t>(-1) - ivmd.base) {
                    report.Error(Code::kIvmdBadRange,
                                 "IVMD Base+Length overflows 64 bits", offset);
                    fatal = true;
                } else {
                    ivmd.end_exclusive = ivmd.base + ivmd.memory_length;
                }
                decoded.ivmd.push_back(std::move(ivmd));
            }
        } else {
            report.Warn(Code::kUnknownIvrsType,
                        "Skipping unrecognized IVRS block type", offset);
        }
        offset = next;
    }
    return !fatal;
}

inline void CheckIvrs(const IvrsTable& decoded, const MemoryMap* map,
                      std::uint64_t max_physical_address, Report& report) {
    const RangeCheckPolicy policy{
        Code::kIvmdBadRange, Code::kIvmdBadAlignment, Code::kIvmdRamOverlap,
        Code::kIvmdKernelOverlap, Code::kIvmdOutOfBounds};
    for (const IvrsIvmd& ivmd : decoded.ivmd) {
        ValidateReservedLengthRange("IVMD", ivmd.base, ivmd.memory_length,
                                    max_physical_address, map, report, policy,
                                    0);
    }
    for (const IvrsIvhd& ivhd : decoded.ivhd) {
        if (ivhd.iommu_base == 0U ||
            ivhd.iommu_base >= max_physical_address) {
            report.Error(Code::kDrhdBadBase,
                         "IVHD IOMMU base is zero or outside the physical "
                         "address space");
            continue;
        }
        if (map != nullptr) {
            const MemRegion* region = map->RegionAt(ivhd.iommu_base);
            if (region != nullptr &&
                (region->type == MemType::kUsableRam ||
                 region->type == MemType::kKernelImage ||
                 region->type == MemType::kHypervisor)) {
                report.Error(Code::kDrhdBadBase,
                             "IVHD IOMMU base aliases RAM or kernel memory");
            } else if (region == nullptr || region->type != MemType::kMmio) {
                report.Error(Code::kDrhdNotMmio,
                             "IVHD IOMMU base is not located in an MMIO region");
            }
        }
    }
}

}  // namespace acpivfy
