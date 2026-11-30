#pragma once

#include <cstdint>
#include <vector>

namespace capsule_audit {

using PhysAddr = std::uint64_t;

struct PhysRange {
    PhysAddr base = 0;
    std::uint64_t length = 0;
};

inline bool range_is_wrapping(PhysAddr base, std::uint64_t length) noexcept {
    return length != 0 && (base + length) < base;
}

inline bool ranges_overlap(const PhysRange& left, const PhysRange& right) noexcept {
    if (left.length == 0 || right.length == 0) {
        return false;
    }
    return left.base < (right.base + right.length) &&
           right.base < (left.base + left.length);
}

enum class RegionType {
    Dram,
    Smram,
    AcpiNvs,
    Mmio,
    Reserved,
};

struct MemoryRegion {
    PhysRange range{};
    RegionType type = RegionType::Reserved;
    const char* name = "";
};

struct PlatformLayout {
    std::vector<MemoryRegion> regions;
};

struct Guid {
    std::uint8_t bytes[16]{};
};

inline bool operator==(const Guid& left, const Guid& right) noexcept {
    for (std::size_t index = 0; index < 16; ++index) {
        if (left.bytes[index] != right.bytes[index]) {
            return false;
        }
    }
    return true;
}

inline bool operator!=(const Guid& left, const Guid& right) noexcept {
    return !(left == right);
}

inline Guid make_efi_guid(std::uint32_t data1,
                          std::uint16_t data2,
                          std::uint16_t data3,
                          std::uint8_t d40,
                          std::uint8_t d41,
                          std::uint8_t d42,
                          std::uint8_t d43,
                          std::uint8_t d44,
                          std::uint8_t d45,
                          std::uint8_t d46,
                          std::uint8_t d47) {
    Guid guid;
    guid.bytes[0] = static_cast<std::uint8_t>(data1);
    guid.bytes[1] = static_cast<std::uint8_t>(data1 >> 8);
    guid.bytes[2] = static_cast<std::uint8_t>(data1 >> 16);
    guid.bytes[3] = static_cast<std::uint8_t>(data1 >> 24);
    guid.bytes[4] = static_cast<std::uint8_t>(data2);
    guid.bytes[5] = static_cast<std::uint8_t>(data2 >> 8);
    guid.bytes[6] = static_cast<std::uint8_t>(data3);
    guid.bytes[7] = static_cast<std::uint8_t>(data3 >> 8);
    guid.bytes[8] = d40;
    guid.bytes[9] = d41;
    guid.bytes[10] = d42;
    guid.bytes[11] = d43;
    guid.bytes[12] = d44;
    guid.bytes[13] = d45;
    guid.bytes[14] = d46;
    guid.bytes[15] = d47;
    return guid;
}

// 6DCBD5ED-E82D-4C44-BDA1-7194199AD92A
inline const Guid& fmp_capsule_guid() {
    static const Guid guid =
        make_efi_guid(0x6DCBD5EDu, 0xE82Du, 0x4C44u,
                      0xBDu, 0xA1u, 0x71u, 0x94u,
                      0x19u, 0x9Au, 0xD9u, 0x2Au);
    return guid;
}

inline constexpr std::uint32_t CAPSULE_FLAGS_PERSIST_ACROSS_RESET = 0x00010000u;
inline constexpr std::uint32_t CAPSULE_FLAGS_POPULATE_SYSTEM_TABLE = 0x00020000u;
inline constexpr std::uint32_t CAPSULE_FLAGS_INITIATE_RESET = 0x00040000u;
inline constexpr std::uint32_t CAPSULE_FLAGS_DEFINED_MASK = 0x00070000u;

inline constexpr std::uint64_t CAPSULE_HEADER_SIZE = 28u;
inline constexpr std::uint64_t SG_DESCRIPTOR_SIZE = 16u;

enum class AuditStatus {
    Ok,
    InvalidArgument,
    SgListCycle,
    SgDescriptorOverlap,
    SgDataBlockOverlap,
    SgDescriptorDataOverlap,
    SgAddressWrap,
    SgTooManyDescriptors,
    SgTooManyContinuations,
    SgTotalSizeOverflow,
    MemoryNotBacked,
    SmramOverlapViolation,
    MmioOverlapViolation,
    AcpiNvsOverlapViolation,
    ReservedOverlapViolation,
    OutsideDram,
    CapsuleTooSmall,
    CapsuleSizeMismatch,
    CapsuleHeaderInvalid,
    CapsuleGuidUnauthorized,
    CapsuleFlagsInvalid,
    FmpHeaderInvalid,
    FmpItemOffsetOutOfRange,
    FmpItemHeaderOutOfRange,
    FmpItemsOverlap,
};

const char* status_name(AuditStatus status);

struct AuditPolicy {
    std::uint32_t max_descriptors = 4096u;
    std::uint32_t max_continuations = 256u;
    std::uint64_t max_total_sg_bytes = 256ull * 1024ull * 1024ull;
    std::uint32_t max_fmp_items = 1024u;
};

struct SgDescriptor {
    std::uint64_t length = 0;
    std::uint64_t address = 0;
};

struct SgNode {
    PhysRange node_range{};
    SgDescriptor descriptor{};
    bool is_continuation = false;
    bool is_terminator = false;
};

struct SgBlock {
    PhysRange range{};
    PhysAddr descriptor_address = 0;
};

struct SgWalkResult {
    AuditStatus status = AuditStatus::Ok;
    std::vector<SgNode> nodes;
    std::vector<SgBlock> data_blocks;
    std::uint64_t total_bytes = 0;
    std::uint32_t continuation_count = 0;
};

}  // namespace capsule_audit
