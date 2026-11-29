// acpivfy/tpm2.hpp - TCG TPM2 ACPI table decoder and policy checks.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "endian.hpp"
#include "ranges.hpp"
#include "report.hpp"
#include "types.hpp"

namespace acpivfy {

inline constexpr std::size_t kTpm2MandatorySize = 50;
inline constexpr std::size_t kTpm2LogFieldsSize = 12;  // LAML(4)+LASA(8).

// Start Methods defined by the TCG ACPI specification.
inline bool IsKnownStartMethod(std::uint32_t method) {
    switch (method) {
        case 1:   // Legacy devices.
        case 2:   // ACPI start method.
        case 3:   // Memory mapped.
        case 6:   // Command response buffer (CRB).
        case 7:   // CRB with ACPI start.
        case 8:   // CRB using MMIO.
        case 11:  // ARM SMC.
        case 12:  // ARM HVC.
            return true;
        default:
            return false;
    }
}

inline bool ParseTpm2(const ByteView& table, Tpm2Table& decoded,
                      Report& report) {
    if (!table.CheckRange(0, kTpm2MandatorySize, report,
                          Code::kTpm2BadLength, "TPM2 mandatory fields")) {
        return false;
    }
    decoded.platform_class = table.U16(36);
    decoded.control_area = table.U32(40);
    decoded.start_method = table.U32(44);

    const std::size_t remaining = table.Size() - kTpm2MandatorySize;
    if (remaining > 0U && remaining < kTpm2LogFieldsSize) {
        report.Warn(Code::kTpm2LogTruncated,
                    "TPM2 table ends inside the optional LAML/LASA log area");
        return true;
    }
    if (remaining >= kTpm2LogFieldsSize) {
        decoded.has_log_area = true;
        decoded.log_area_min_length = table.U32(50);
        decoded.log_area_start = table.U64(54);
    }
    return true;
}

inline void CheckTpm2(const Tpm2Table& decoded, const MemoryMap* map,
                      std::uint64_t max_physical_address, Report& report) {
    if (!IsKnownStartMethod(decoded.start_method)) {
        report.Error(Code::kTpm2BadStartMethod,
                     "TPM2 Start Method is not a defined TCG value");
    }

    const std::uint64_t control =
        static_cast<std::uint64_t>(decoded.control_area);
    if (control == 0U) {
        report.Error(Code::kTpm2ControlZero,
                     "TPM2 Control Area physical address is zero");
    } else {
        if (control >= max_physical_address) {
            report.Error(Code::kTpm2ControlOutOfBounds,
                         "TPM2 Control Area exceeds the physical address space");
        }
        if (map != nullptr) {
            const MemRegion* region = map->RegionAt(control);
            if (region != nullptr &&
                (region->type == MemType::kUsableRam ||
                 region->type == MemType::kKernelImage ||
                 region->type == MemType::kHypervisor)) {
                report.Error(Code::kTpm2ControlRam,
                             "TPM2 Control Area points into Usable RAM or "
                             "kernel memory");
            }
        }
    }

    if (!decoded.has_log_area) {
        return;
    }
    const std::uint64_t lasa = decoded.log_area_start;
    const std::uint64_t laml =
        static_cast<std::uint64_t>(decoded.log_area_min_length);
    if (lasa == 0U && laml != 0U) {
        report.Error(Code::kTpm2LogLamlWithoutLasa,
                     "TPM2 LAML is non-zero but LASA is zero");
        return;
    }
    if (lasa == 0U) {
        return;  // No log area described.
    }
    if (laml == 0U) {
        report.Warn(Code::kTpm2LogTruncated,
                    "TPM2 LASA is set but LAML log length is zero");
        return;
    }
    if (!IsPageAligned(lasa)) {
        report.Warn(Code::kTpm2LogMisaligned,
                    "TPM2 LASA log area is not 4 KiB aligned");
    }
    std::uint64_t log_end = 0;
    if (!CheckedAdd32(lasa, decoded.log_area_min_length, log_end)) {
        report.Error(Code::kTpm2LogOverflow,
                     "TPM2 LASA+LAML overflows 64 bits");
        return;
    }
    if (log_end > max_physical_address) {
        report.Error(Code::kTpm2LogOutOfBounds,
                     "TPM2 log area extends past the physical address space");
    }
    if (map != nullptr &&
        (map->OverlapsType(lasa, log_end, MemType::kUsableRam) ||
         map->OverlapsType(lasa, log_end, MemType::kKernelImage) ||
         map->OverlapsType(lasa, log_end, MemType::kHypervisor))) {
        report.Error(Code::kTpm2LogRam,
                     "TPM2 log area (LASA/LAML) overlaps Usable RAM or "
                     "kernel memory");
    }
}

}  // namespace acpivfy
