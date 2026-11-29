// acpivfy/sdev.hpp - ACPI Secure DEVices (SDEV) table decoder.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "endian.hpp"
#include "report.hpp"
#include "types.hpp"

namespace acpivfy {

inline constexpr std::size_t kSdevPrefixSize = 40;
inline constexpr std::uint8_t kSdevTypeAcpiNamespace = 1;
inline constexpr std::uint8_t kSdevTypePciEndpoint = 2;

namespace detail {

inline bool NulTerminated(const ByteView& table, std::size_t start,
                          std::size_t end) {
    for (std::size_t index = start; index < end; ++index) {
        if (table.U8(index) == 0U) {
            return true;
        }
    }
    return false;
}

}  // namespace detail

inline bool ParseSdev(const ByteView& table, SdevTable& decoded,
                      Report& report) {
    if (!table.CheckRange(0, kSdevPrefixSize, report,
                          Code::kSdevEntryTruncated, "SDEV prefix")) {
        return false;
    }

    bool fatal = false;
    std::size_t offset = kSdevPrefixSize;
    const std::size_t total = table.Size();
    while (offset < total) {
        if (!table.CheckRange(offset, 4, report, Code::kSdevEntryTruncated,
                              "SDEV entry header")) {
            return false;
        }
        const std::uint8_t type = table.U8(offset);
        const std::uint8_t flags = table.U8(offset + 1);
        const std::uint16_t raw_length = table.U16(offset + 2);
        (void)flags;
        if (raw_length == 0U) {
            report.Error(Code::kSdevZeroLength,
                         "SDEV entry declares Length=0", offset + 2);
            return false;
        }
        const std::size_t entry_length = static_cast<std::size_t>(raw_length);
        std::size_t next = 0;
        if (!CheckedAdd(offset, entry_length, next) || next > total) {
            report.Error(Code::kSdevEntryOverflow,
                         "SDEV entry length overruns the table image",
                         offset + 2);
            return false;
        }

        if (type == kSdevTypeAcpiNamespace) {
            if (entry_length < 10U) {
                report.Error(Code::kSdevEntryTruncated,
                             "ACPI Namespace SDEV entry is shorter than 10 "
                             "bytes",
                             offset);
                return false;
            }
            const std::uint16_t vendor_length = table.U16(offset + 4);
            if (vendor_length > entry_length - 6U) {
                report.Error(Code::kSdevEntryOverflow,
                             "SDEV vendor data length exceeds its entry",
                             offset + 4);
                return false;
            }
            const std::size_t name_end =
                next - static_cast<std::size_t>(vendor_length);
            if (name_end <= offset + 6U) {
                report.Error(Code::kSdevEntryTruncated,
                             "SDEV ACPI entry has no room for a device name",
                             offset);
                return false;
            }
            if (!detail::NulTerminated(table, offset + 6U, name_end)) {
                report.Error(Code::kSdevBadName,
                             "ACPI device identifier is not NUL terminated",
                             offset + 6);
                fatal = true;
            } else {
                SdevAcpiDevice entry;
                entry.length = raw_length;
                entry.vendor_data_length = vendor_length;
                const char* text =
                    reinterpret_cast<const char*>(table.Data() + offset + 6U);
                const std::size_t capacity = name_end - (offset + 6U);
                const std::size_t text_length =
                    std::strlen(text) < capacity ? std::strlen(text)
                                                 : capacity;
                entry.device_identifier.assign(text, text_length);
                decoded.acpi_devices.push_back(std::move(entry));
            }
        } else if (type == kSdevTypePciEndpoint) {
            if (entry_length < 14U) {
                report.Error(Code::kSdevEntryTruncated,
                             "PCIe Endpoint SDEV entry is shorter than 14 "
                             "bytes",
                             offset);
                return false;
            }
            const std::uint16_t vendor_length = table.U16(offset + 12);
            if (vendor_length > entry_length - 14U) {
                report.Error(Code::kSdevEntryOverflow,
                             "SDEV vendor data length exceeds its entry",
                             offset + 12);
                return false;
            }
            SdevPciEndpoint entry;
            entry.length = raw_length;
            entry.segment = table.U16(offset + 4);
            entry.start_bus = table.U8(offset + 6);
            entry.start_device = table.U8(offset + 7);
            entry.start_function = table.U8(offset + 8);
            entry.end_bus = table.U8(offset + 9);
            entry.end_device = table.U8(offset + 10);
            entry.end_function = table.U8(offset + 11);
            entry.vendor_data_length = vendor_length;

            bool bad_path = false;
            if (entry.start_device > 31U || entry.end_device > 31U) {
                report.Error(Code::kSdevBadDevice,
                             "SDEV PCIe device number exceeds 31",
                             offset + 7);
                bad_path = true;
            }
            if (entry.start_function > 7U || entry.end_function > 7U) {
                report.Error(Code::kSdevBadFunction,
                             "SDEV PCIe function number exceeds 7",
                             offset + 8);
                bad_path = true;
            }
            if (entry.start_bus > entry.end_bus) {
                report.Error(Code::kSdevBadBus,
                             "SDEV PCIe start bus is greater than end bus",
                             offset + 6);
                bad_path = true;
            }
            if (!bad_path) {
                decoded.pci_endpoints.push_back(std::move(entry));
            }
        } else {
            report.Error(Code::kSdevBadType, "Unknown SDEV entry type", offset);
            fatal = true;
        }
        offset = next;
    }
    return !fatal;
}

}  // namespace acpivfy
