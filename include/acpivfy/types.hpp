// acpivfy/types.hpp - decoded, value-semantic representations of the four
// firmware tables and of the host physical memory map.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace acpivfy {

enum class TableKind { kUnknown, kDmar, kIvrs, kTpm2, kSdev };

struct SdtHeader {
    char signature[5] = {};  // NUL terminated copy of the 4-byte tag.
    std::uint32_t length = 0;
    std::uint8_t revision = 0;
    std::uint8_t checksum = 0;
    char oem_id[7] = {};
    char oem_table_id[9] = {};
    std::uint32_t oem_revision = 0;
    std::uint32_t asl_compiler_id = 0;
    std::uint32_t asl_compiler_revision = 0;
};

// ---------------------------------------------------------------- DMAR.

struct DmarDevicePath {
    std::uint8_t device = 0;
    std::uint8_t function = 0;
};

struct DmarDeviceScope {
    std::uint8_t type = 0;
    std::uint8_t enumeration_id = 0;
    std::uint8_t start_bus = 0;
    std::vector<DmarDevicePath> paths;
};

struct DmarDrhd {
    std::uint16_t length = 0;
    std::uint8_t flags = 0;
    bool include_pci_all = false;
    std::uint16_t segment = 0;
    std::uint64_t register_base = 0;
    std::vector<DmarDeviceScope> scopes;
};

struct DmarRmrr {
    std::uint16_t length = 0;
    std::uint16_t segment = 0;
    std::uint64_t base = 0;
    std::uint64_t limit = 0;
    std::vector<DmarDeviceScope> scopes;
};

struct DmarAtsr {
    std::uint16_t length = 0;
    std::uint8_t flags = 0;
    std::uint16_t segment = 0;
    std::vector<DmarDeviceScope> scopes;
};

struct DmarRhsa {
    std::uint16_t length = 0;
    std::uint32_t proximity_domain = 0;
    std::uint64_t base = 0;
};

struct DmarTable {
    std::uint8_t host_address_width = 0;  // number of physical address bits.
    std::uint8_t flags = 0;
    bool intr_remap = false;              // DMAR flag bit 0.
    bool x2apic_opt_out = false;          // DMAR flag bit 1.
    std::vector<DmarDrhd> drhd;
    std::vector<DmarRmrr> rmrr;
    std::vector<DmarAtsr> atsr;
    std::vector<DmarRhsa> rhsa;
};

// ---------------------------------------------------------------- IVRS.

struct IvhdEntry {
    std::uint8_t type = 0;
    std::uint16_t length = 0;
    std::uint16_t device_id = 0;
    std::uint8_t raw_flags = 0;
};

struct IvrsIvhd {
    std::uint8_t type = 0;               // 0x10, 0x11 or 0x40.
    std::uint16_t length = 0;
    std::uint16_t device_id = 0;
    std::uint16_t capability_offset = 0;
    std::uint64_t iommu_base = 0;
    std::uint16_t pci_segment = 0;
    std::uint16_t iommu_flags = 0;
    std::uint32_t iommu_efr = 0;         // Only meaningful for type 0x40.
    std::vector<IvhdEntry> entries;
};

struct IvrsIvmd {
    std::uint8_t type = 0;               // 0x20, 0x21 or 0x22.
    std::uint16_t length = 0;
    std::uint16_t device_id = 0;
    std::uint16_t aux_data = 0;
    std::uint64_t reserved = 0;
    std::uint64_t base = 0;
    std::uint64_t memory_length = 0;
    std::uint64_t end_exclusive = 0;     // base + memory_length, overflow checked.
};

struct IvrsTable {
    std::uint32_t iv_info = 0;
    bool efr_supported = false;          // IVinfo bit 0.
    std::vector<IvrsIvhd> ivhd;
    std::vector<IvrsIvmd> ivmd;
};

// ---------------------------------------------------------------- TPM2.

struct Tpm2Table {
    std::uint16_t platform_class = 0;
    std::uint32_t control_area = 0;      // 32-bit physical address.
    std::uint32_t start_method = 0;
    bool has_log_area = false;
    std::uint32_t log_area_min_length = 0;  // LAML.
    std::uint64_t log_area_start = 0;       // LASA.
};

// ---------------------------------------------------------------- SDEV.

struct SdevAcpiDevice {
    std::uint16_t length = 0;
    std::uint16_t vendor_data_length = 0;
    std::string device_identifier;
};

struct SdevPciEndpoint {
    std::uint16_t length = 0;
    std::uint16_t segment = 0;
    std::uint16_t start_bus = 0;
    std::uint8_t start_device = 0;
    std::uint8_t start_function = 0;
    std::uint8_t end_bus = 0;
    std::uint8_t end_device = 0;
    std::uint8_t end_function = 0;
    std::uint16_t vendor_data_length = 0;
};

struct SdevTable {
    std::vector<SdevAcpiDevice> acpi_devices;
    std::vector<SdevPciEndpoint> pci_endpoints;
};

// --------------------------------------------------------- Memory map.

enum class MemType {
    kUsableRam,
    kReserved,
    kAcpiReclaimable,
    kAcpiNvs,
    kMmio,
    kKernelImage,
    kHypervisor
};

struct MemRegion {
    std::uint64_t base = 0;
    std::uint64_t length = 0;
    MemType type = MemType::kReserved;
};

class MemoryMap {
public:
    // Rejects zero-length entries, address overflow and overlapping regions.
    bool AddRegion(std::uint64_t base, std::uint64_t length, MemType type,
                   std::string* error = nullptr) {
        if (length == 0) {
            if (error != nullptr) {
                *error = "zero-length memory region";
            }
            return false;
        }
        std::uint64_t end = 0;
        if (!CheckedAddEnd(base, length, end)) {
            if (error != nullptr) {
                *error = "memory region overflows the address space";
            }
            return false;
        }
        for (const MemRegion& existing : regions_) {
            if (base < existing.base + existing.length &&
                existing.base < end) {
                if (error != nullptr) {
                    *error = "memory regions overlap";
                }
                return false;
            }
        }
        regions_.push_back(MemRegion{base, length, type});
        return true;
    }

    const std::vector<MemRegion>& Regions() const { return regions_; }

    const MemRegion* RegionAt(std::uint64_t address) const {
        for (const MemRegion& region : regions_) {
            if (address >= region.base &&
                address < region.base + region.length) {
                return &region;
            }
        }
        return nullptr;
    }

    bool OverlapsType(std::uint64_t base, std::uint64_t end_exclusive,
                      MemType type) const {
        if (end_exclusive <= base) {
            return false;
        }
        for (const MemRegion& region : regions_) {
            if (region.type != type) {
                continue;
            }
            const std::uint64_t region_end = region.base + region.length;
            if (base < region_end && region.base < end_exclusive) {
                return true;
            }
        }
        return false;
    }

private:
    static bool CheckedAddEnd(std::uint64_t base, std::uint64_t length,
                              std::uint64_t& end) {
        if (length > static_cast<std::uint64_t>(-1) - base) {
            return false;
        }
        end = base + length;
        return true;
    }

    std::vector<MemRegion> regions_;
};

}  // namespace acpivfy
