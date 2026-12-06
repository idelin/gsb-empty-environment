// SPDX-License-Identifier: MIT
//
// Core types and wire constants for the virtio-iommu control-plane and
// DMA translation kernel.
//
// The numeric constants match the virtio-iommu specification wire values
// (see the VIRTIO_IOMMU_T_*, VIRTIO_IOMMU_S_* and VIRTIO_IOMMU_MAP_F_*
// definitions in include/uapi/linux/virtio_iommu.h and the OASIS
// virtio specification, section "IOMMU device").

#ifndef VIRTIO_IOMMU_TYPES_HPP
#define VIRTIO_IOMMU_TYPES_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace virtio_iommu {

// ---------------------------------------------------------------------------
// Control request types (virtio-iommu request head `type` field).
// ---------------------------------------------------------------------------
inline constexpr std::uint8_t kRequestAttach = 0x01;  // VIRTIO_IOMMU_T_ATTACH
inline constexpr std::uint8_t kRequestDetach = 0x02;  // VIRTIO_IOMMU_T_DETACH
inline constexpr std::uint8_t kRequestMap    = 0x03;  // VIRTIO_IOMMU_T_MAP
inline constexpr std::uint8_t kRequestUnmap  = 0x04;  // VIRTIO_IOMMU_T_UNMAP
inline constexpr std::uint8_t kRequestSync   = 0x05;  // VIRTIO_IOMMU_T_SYNC

// ---------------------------------------------------------------------------
// Control request status codes (virtio-iommu response tail `status` field).
// The values are part of the wire ABI and must not be renumbered.
// ---------------------------------------------------------------------------
enum class Status : std::uint8_t {
    Ok       = 0x00,  // VIRTIO_IOMMU_S_OK
    Invalid  = 0x02,  // VIRTIO_IOMMU_S_INVAL
    NoMemory  = 0x03,  // VIRTIO_IOMMU_S_NOMEM
    NotFound = 0x04,  // VIRTIO_IOMMU_S_NOTFOUND
    Busy     = 0x05,  // VIRTIO_IOMMU_S_BUSY
    Range    = 0x06,  // VIRTIO_IOMMU_S_RANGE
};

// Wire-value aliases so callers can use the specification names directly.
inline constexpr std::uint8_t VIRTIO_IOMMU_S_OK       = 0x00;
inline constexpr std::uint8_t VIRTIO_IOMMU_S_INVAL     = 0x02;
inline constexpr std::uint8_t VIRTIO_IOMMU_S_NOMEM    = 0x03;
inline constexpr std::uint8_t VIRTIO_IOMMU_S_NOTFOUND  = 0x04;
inline constexpr std::uint8_t VIRTIO_IOMMU_S_BUSY     = 0x05;
inline constexpr std::uint8_t VIRTIO_IOMMU_S_RANGE     = 0x06;

inline std::uint8_t status_code(Status status) noexcept {
    return static_cast<std::uint8_t>(status);
}

inline const char* status_name(Status status) noexcept {
    switch (status) {
        case Status::Ok:       return "VIRTIO_IOMMU_S_OK";
        case Status::Invalid:  return "VIRTIO_IOMMU_S_INVAL";
        case Status::NoMemory: return "VIRTIO_IOMMU_S_NOMEM";
        case Status::NotFound: return "VIRTIO_IOMMU_S_NOTFOUND";
        case Status::Busy:     return "VIRTIO_IOMMU_S_BUSY";
        case Status::Range:    return "VIRTIO_IOMMU_S_RANGE";
    }
    return "VIRTIO_IOMMU_S_UNKNOWN";
}

// ---------------------------------------------------------------------------
// ATTACH request flags.
// ---------------------------------------------------------------------------
inline constexpr std::uint32_t kAttachFlagBypass = 1u << 0;
inline constexpr std::uint32_t kAttachFlagKnownMask = kAttachFlagBypass;

// ---------------------------------------------------------------------------
// MAP request flags.  READ/WRITE are protection bits, MMIO is a memory
// type attribute (VIRTIO_IOMMU_MAP_F_MMIO).  Any bit outside
// kMapFlagKnownMask is an unknown flag and must be rejected with INVAL.
// ---------------------------------------------------------------------------
inline constexpr std::uint32_t kMapFlagRead  = 1u << 0;  // VIRTIO_IOMMU_MAP_F_READ
inline constexpr std::uint32_t kMapFlagWrite = 1u << 1;  // VIRTIO_IOMMU_MAP_F_WRITE
inline constexpr std::uint32_t kMapFlagMmio  = 1u << 2;  // VIRTIO_IOMMU_MAP_F_MMIO
inline constexpr std::uint32_t kMapFlagKnownMask =
    kMapFlagRead | kMapFlagWrite | kMapFlagMmio;  // 0x7

// Default device page_size_mask: bit 12 set -> 4 KiB mapping granularity.
// The mask is the virtio-iommu configuration bitmap: bit N means that
// 2^N-byte page sizes are supported; the least significant set bit defines
// the mandatory mapping granularity.
inline constexpr std::uint64_t kDefaultPageSizeMask = 1ULL << 12;

// Sentinel used when an endpoint is not attached to any domain.
inline constexpr std::uint32_t kNoDomain = UINT32_MAX;

// ---------------------------------------------------------------------------
// A single IOVA mapping interval.
//
// The IOVA range is inclusive on both ends, matching the virtio-iommu
// MAP/UNMAP wire fields (virt_end is the last mapped IOVA byte):
//     mapped bytes = virt_end - virt_start + 1
// The translated physical address of `virt_start` is `phys_start`; any
// address inside the interval translates to
//     phys_start + (iova - virt_start).
// ---------------------------------------------------------------------------
struct Mapping {
    std::uint64_t virt_start = 0;
    std::uint64_t virt_end   = 0;  // inclusive
    std::uint64_t phys_start = 0;
    std::uint32_t flags      = 0;  // kMapFlag* combination

    std::uint64_t byte_count() const noexcept {
        return virt_end - virt_start + 1;
    }

    bool contains(std::uint64_t address) const noexcept {
        return virt_start <= address && address <= virt_end;
    }

    bool overlaps(const Mapping& other) const noexcept {
        return virt_start <= other.virt_end && other.virt_start <= virt_end;
    }
};

// DMA access direction used by the translation kernel.
enum class DmaAccess {
    Read,
    Write,
};

// Reason why a DMA translation failed.
enum class FaultReason {
    None,             // translation succeeded
    NoEndpoint,       // endpoint id is unknown to the controller
    NoDomain,         // endpoint references a missing domain
    Unmapped,         // no mapping covers the DMA address / span
    PermissionDenied, // mapping lacks READ/WRITE for the access
    AddressOverflow,  // DMA span or physical range overflows u64
};

inline const char* fault_reason_name(FaultReason reason) noexcept {
    switch (reason) {
        case FaultReason::None:             return "none";
        case FaultReason::NoEndpoint:       return "no-endpoint";
        case FaultReason::NoDomain:         return "no-domain";
        case FaultReason::Unmapped:         return "unmapped";
        case FaultReason::PermissionDenied: return "permission-denied";
        case FaultReason::AddressOverflow:   return "address-overflow";
    }
    return "unknown";
}

// Result of translating a single DMA address.
struct TranslationResult {
    bool ok = false;
    std::uint64_t iova = 0;
    std::uint64_t phys = 0;
    bool is_mmio = false;
    std::uint32_t mapping_flags = 0;
    FaultReason fault = FaultReason::None;
    std::uint64_t fault_address = 0;

    static TranslationResult success(std::uint64_t iova, std::uint64_t phys,
                                     std::uint32_t flags) {
        TranslationResult result;
        result.ok = true;
        result.iova = iova;
        result.phys = phys;
        result.is_mmio = (flags & kMapFlagMmio) != 0;
        result.mapping_flags = flags;
        return result;
    }

    static TranslationResult failure(FaultReason reason, std::uint64_t address) {
        TranslationResult result;
        result.ok = false;
        result.fault = reason;
        result.fault_address = address;
        return result;
    }
};

// One contiguous translated segment of a (possibly scatter-gather) DMA span.
struct DmaSegment {
    std::uint64_t iova_start = 0;
    std::uint64_t size = 0;
    std::uint64_t phys_start = 0;
    std::uint32_t flags = 0;
};

// Result of translating a whole DMA buffer range, which may cross page and
// mapping boundaries.  On failure `fault_address` identifies the first byte
// that could not be translated.
struct DmaTranslation {
    bool ok = false;
    std::vector<DmaSegment> segments;
    FaultReason fault = FaultReason::None;
    std::uint64_t fault_address = 0;

    static DmaTranslation failure(FaultReason reason, std::uint64_t address) {
        DmaTranslation result;
        result.ok = false;
        result.fault = reason;
        result.fault_address = address;
        return result;
    }
};

// Derive the mandatory mapping granularity (a power of two) from a
// virtio-iommu page_size_mask bitmap: the least significant set bit.
// A zero mask is treated as the spec default 4 KiB (a conforming device
// always sets at least one bit).
inline std::uint64_t page_granularity(std::uint64_t page_size_mask) noexcept {
    if (page_size_mask == 0) {
        return 1ULL << 12;
    }
    return page_size_mask & (~page_size_mask + 1ULL);  // lowest set bit
}

// Alignment mask (granularity - 1) for the derived page granularity.
inline std::uint64_t page_alignment_mask(std::uint64_t page_size_mask) noexcept {
    return page_granularity(page_size_mask) - 1;
}

inline bool is_aligned_to_granule(std::uint64_t address,
                                 std::uint64_t page_size_mask) noexcept {
    return (address & page_alignment_mask(page_size_mask)) == 0;
}

}  // namespace virtio_iommu

#endif  // VIRTIO_IOMMU_TYPES_HPP
