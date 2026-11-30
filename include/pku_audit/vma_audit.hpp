#pragma once

#include "common.hpp"

#include <cstdint>
#include <vector>

namespace pku_audit {

enum class RegionKind {
    kSensitiveData,
    kKeyMaterial,
    kUntrustedCode,
    kUntrustedStack,
    kTrustedCode,
    kOther,
};

struct VmaRegion {
    std::uint64_t startAddress = 0;
    std::uint64_t endAddress = 0;  // exclusive, page-aligned
    int pkey = 0;                  // -1 means no protection key assigned
    RegionKind kind = RegionKind::kOther;
    bool readable = true;
    bool writable = false;
    bool executable = false;

    constexpr bool isSensitive() const noexcept {
        return kind == RegionKind::kSensitiveData ||
               kind == RegionKind::kKeyMaterial;
    }

    constexpr bool isUntrusted() const noexcept {
        return kind == RegionKind::kUntrustedCode ||
               kind == RegionKind::kUntrustedStack;
    }
};

struct VmaAuditPolicy {
    bool requireSensitiveNonZeroPkey = true;
    bool rejectSharedPages = true;
    bool rejectSharedPkey = true;
    bool rejectUnalignedRegions = true;
    bool rejectAddressWrap = true;
};

// Audits the complete process VMA table together with its pkey bindings.
AuditReport auditVmaTable(const std::vector<VmaRegion>& regions,
                          const VmaAuditPolicy& policy = VmaAuditPolicy{});

// True when two inclusive-page ranges overlap by at least one 4 KiB page.
bool pageRangesOverlap(const VmaRegion& left, const VmaRegion& right) noexcept;

}  // namespace pku_audit
