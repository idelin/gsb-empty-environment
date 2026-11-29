// acpivfy/dmar.hpp - Intel VT-d DMAR table decoder and policy checks.
#pragma once

#include <cstddef>
#include <cstdint>

#include "endian.hpp"
#include "ranges.hpp"
#include "report.hpp"
#include "types.hpp"

namespace acpivfy {

inline constexpr std::size_t kDmarPrefixSize = 48;
inline constexpr std::uint16_t kDmarTypeDrhd = 0;
inline constexpr std::uint16_t kDmarTypeRmrr = 1;
inline constexpr std::uint16_t kDmarTypeAtsr = 2;
inline constexpr std::uint16_t kDmarTypeRhsa = 4;

namespace detail {

inline bool ParseDeviceScopes(const ByteView& table, std::size_t start,
                              std::size_t end,
                              std::vector<DmarDeviceScope>& scopes,
                              Report& report) {
    bool ok = true;
    std::size_t cursor = start;
    while (cursor < end) {
        if (!table.CheckRange(cursor, 4, report, Code::kScopeTruncated,
                              "Device Scope header")) {
            return false;
        }
        const std::uint8_t scope_length = table.U8(cursor + 1);
        if (scope_length < 4) {
            report.Error(Code::kScopeBadLength,
                         "Device Scope Length is smaller than its 4-byte header",
                         cursor + 1);
            return false;
        }
        const std::size_t scope_size = static_cast<std::size_t>(scope_length);
        if (scope_size > end - cursor) {
            report.Error(Code::kScopeTruncated,
                         "Device Scope extends past its parent structure",
                         cursor + 1);
            return false;
        }

        DmarDeviceScope scope;
        scope.type = table.U8(cursor);
        scope.enumeration_id = table.U8(cursor + 2);
        scope.start_bus = table.U8(cursor + 3);

        static constexpr std::uint8_t kKnownScopeTypes[] = {1, 2, 3, 4, 5};
        bool known_type = false;
        for (std::uint8_t candidate : kKnownScopeTypes) {
            if (candidate == scope.type) {
                known_type = true;
                break;
            }
        }
        if (!known_type) {
            report.Warn(Code::kScopeUnknownType,
                        "Unknown DMAR Device Scope type", cursor);
        }

        const std::size_t payload = scope_size - 4U;
        if ((payload % 2U) != 0U) {
            report.Warn(Code::kScopeOddPath,
                        "Device Scope has an odd number of PCI path bytes",
                        cursor + 1);
        }
        const std::size_t path_count = payload / 2U;
        for (std::size_t path_index = 0; path_index < path_count;
             ++path_index) {
            const std::size_t path_offset = cursor + 4U + path_index * 2U;
            const std::uint8_t device = table.U8(path_offset);
            const std::uint8_t function = table.U8(path_offset + 1);
            if (device > 31U || function > 7U) {
                report.Error(Code::kScopeBadPath,
                             "PCI Device Scope path encodes an out-of-range "
                             "device/function number",
                             path_offset);
                ok = false;
            }
            scope.paths.push_back(DmarDevicePath{device, function});
        }
        scopes.push_back(std::move(scope));
        cursor += scope_size;
    }
    return ok;
}

}  // namespace detail

// Structural decode. Returns false only on fatal framing errors; semantic
// findings are accumulated on the report regardless.
inline bool ParseDmar(const ByteView& table, DmarTable& decoded,
                      Report& report) {
    if (!table.CheckRange(0, kDmarPrefixSize, report,
                          Code::kDmarEntryTruncated, "DMAR prefix")) {
        return false;
    }
    decoded.host_address_width = table.U8(36);
    decoded.flags = table.U8(37);
    decoded.intr_remap = (decoded.flags & 0x1U) != 0U;
    decoded.x2apic_opt_out = (decoded.flags & 0x2U) != 0U;

    bool fatal = false;
    std::size_t offset = kDmarPrefixSize;
    const std::size_t total = table.Size();
    while (offset < total) {
        if (!table.CheckRange(offset, 4, report, Code::kDmarEntryTruncated,
                              "DMAR structure header")) {
            return false;
        }
        const std::uint16_t type = table.U16(offset);
        const std::uint16_t raw_length = table.U16(offset + 2);
        if (raw_length == 0U) {
            // A zero length would make the walker spin forever.
            report.Error(Code::kDmarZeroLength,
                         "DMAR structure declares Length=0", offset + 2);
            return false;
        }
        const std::size_t structure_length =
            static_cast<std::size_t>(raw_length);
        std::size_t next = 0;
        if (!CheckedAdd(offset, structure_length, next) || next > total) {
            report.Error(Code::kDmarEntryOverflow,
                         "DMAR structure length overruns the table image",
                         offset + 2);
            return false;
        }

        switch (type) {
            case kDmarTypeDrhd: {
                if (structure_length < 16U) {
                    report.Error(Code::kDmarEntryTruncated,
                                 "DRHD structure is shorter than 16 bytes",
                                 offset);
                    fatal = true;
                    break;
                }
                DmarDrhd entry;
                entry.length = raw_length;
                entry.flags = table.U8(offset + 4);
                entry.include_pci_all = (entry.flags & 0x1U) != 0U;
                entry.segment = table.U16(offset + 6);
                entry.register_base = table.U64(offset + 8);
                detail::ParseDeviceScopes(table, offset + 16U, next,
                                          entry.scopes, report);
                decoded.drhd.push_back(std::move(entry));
                break;
            }
            case kDmarTypeRmrr: {
                if (structure_length < 24U) {
                    report.Error(Code::kDmarEntryTruncated,
                                 "RMRR structure is shorter than 24 bytes",
                                 offset);
                    fatal = true;
                    break;
                }
                DmarRmrr entry;
                entry.length = raw_length;
                entry.segment = table.U16(offset + 6);
                entry.base = table.U64(offset + 16);
                entry.limit = table.U64(offset + 24);
                detail::ParseDeviceScopes(table, offset + 32U, next,
                                          entry.scopes, report);
                decoded.rmrr.push_back(std::move(entry));
                break;
            }
            case kDmarTypeAtsr: {
                if (structure_length < 8U) {
                    report.Error(Code::kDmarEntryTruncated,
                                 "ATSR structure is shorter than 8 bytes",
                                 offset);
                    fatal = true;
                    break;
                }
                DmarAtsr entry;
                entry.length = raw_length;
                entry.flags = table.U8(offset + 4);
                entry.segment = table.U16(offset + 6);
                detail::ParseDeviceScopes(table, offset + 8U, next,
                                          entry.scopes, report);
                decoded.atsr.push_back(std::move(entry));
                break;
            }
            case kDmarTypeRhsa: {
                if (structure_length < 20U) {
                    report.Error(Code::kDmarEntryTruncated,
                                 "RHSA structure is shorter than 20 bytes",
                                 offset);
                    fatal = true;
                    break;
                }
                DmarRhsa entry;
                entry.length = raw_length;
                entry.proximity_domain = table.U32(offset + 8);
                entry.base = table.U64(offset + 12);
                decoded.rhsa.push_back(std::move(entry));
                break;
            }
            default:
                report.Warn(Code::kUnknownDmarType,
                            "Skipping unrecognized DMAR structure type",
                            offset);
                break;
        }
        offset = next;
    }
    return !fatal;
}

inline void CheckDmar(const DmarTable& decoded, const MemoryMap* map,
                      std::uint64_t max_physical_address, Report& report) {
    if (decoded.host_address_width == 0U ||
        decoded.host_address_width > 64U) {
        report.Warn(Code::kDmarBadHaw,
                    "DMAR Host Address Width is outside the 1..64 bit range");
    }
    if (!decoded.intr_remap) {
        report.Warn(Code::kIntrRemapDisabled,
                    "DMAR INTR_REMAP flag is clear: interrupt remapping is "
                    "disabled (downgrade risk)");
    }
    if (decoded.x2apic_opt_out) {
        report.Warn(Code::kX2apicOptOutSet,
                    "DMAR X2APIC_OPT_OUT flag is set: x2APIC is forced off");
    }

    int include_all_count = 0;
    for (const DmarDrhd& drhd : decoded.drhd) {
        if (drhd.include_pci_all) {
            ++include_all_count;
        }
        if (drhd.register_base == 0U ||
            drhd.register_base >= max_physical_address) {
            report.Error(Code::kDrhdBadBase,
                         "DRHD register base is zero or outside the physical "
                         "address space");
            continue;
        }
        if (map != nullptr) {
            const MemRegion* region = map->RegionAt(drhd.register_base);
            if (region != nullptr &&
                (region->type == MemType::kUsableRam ||
                 region->type == MemType::kKernelImage ||
                 region->type == MemType::kHypervisor)) {
                report.Error(Code::kDrhdBadBase,
                             "DRHD register base aliases RAM or kernel memory");
            } else if (region == nullptr || region->type != MemType::kMmio) {
                report.Error(Code::kDrhdNotMmio,
                             "DRHD register base is not located in an MMIO "
                             "region of the memory map");
            }
        }
    }
    if (include_all_count > 1) {
        report.Error(Code::kDrhdDuplicateIncludeAll,
                     "More than one DRHD sets INCLUDE_PCI_ALL");
    }
    if (decoded.drhd.empty() || include_all_count == 0) {
        report.Warn(Code::kDrhdMissingIncludeAll,
                    "No DRHD with INCLUDE_PCI_ALL covers unlisted devices");
    }

    const RangeCheckPolicy policy;
    for (const DmarRmrr& rmrr : decoded.rmrr) {
        ValidateReservedRange("RMRR", rmrr.base, rmrr.limit,
                              max_physical_address, map, report, policy, 0);
    }
}

}  // namespace acpivfy
