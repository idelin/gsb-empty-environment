#pragma once

#include <cassert>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "capsule_audit/types.hpp"
#include "test_support.hpp"

namespace test_support {

inline void put_le16(std::uint8_t* bytes, std::uint16_t value) {
    bytes[0] = static_cast<std::uint8_t>(value);
    bytes[1] = static_cast<std::uint8_t>(value >> 8);
}

inline void put_le32(std::uint8_t* bytes, std::uint32_t value) {
    bytes[0] = static_cast<std::uint8_t>(value);
    bytes[1] = static_cast<std::uint8_t>(value >> 8);
    bytes[2] = static_cast<std::uint8_t>(value >> 16);
    bytes[3] = static_cast<std::uint8_t>(value >> 24);
}

inline void put_le64(std::uint8_t* bytes, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        bytes[shift / 8] =
            static_cast<std::uint8_t>(value >> shift);
    }
}

inline std::vector<std::uint8_t> make_descriptor(std::uint64_t length,
                                                 std::uint64_t address) {
    std::vector<std::uint8_t> bytes(
        static_cast<std::size_t>(SG_DESCRIPTOR_SIZE), 0u);
    put_le64(bytes.data(), length);
    put_le64(bytes.data() + 8, address);
    return bytes;
}

struct Platform {
    static constexpr PhysAddr DRAM_BASE = 0x100000ull;
    static constexpr PhysAddr DRAM_END = 0x40000000ull;
    static constexpr PhysAddr SMRAM_BASE = 0x7F000000ull;
    static constexpr PhysAddr SMRAM_END = 0x80000000ull;
    static constexpr PhysAddr MMIO_BASE = 0xE0000000ull;
    static constexpr PhysAddr MMIO_END = 0xF0000000ull;
    static constexpr PhysAddr NVS_BASE = 0x6E000000ull;
    static constexpr PhysAddr NVS_END = 0x6E010000ull;
};

inline PlatformLayout make_layout() {
    PlatformLayout layout;
    layout.regions.push_back(
        MemoryRegion{PhysRange{Platform::DRAM_BASE,
                               Platform::DRAM_END - Platform::DRAM_BASE},
                     RegionType::Dram, "DRAM"});
    layout.regions.push_back(
        MemoryRegion{PhysRange{Platform::NVS_BASE,
                               Platform::NVS_END - Platform::NVS_BASE},
                     RegionType::AcpiNvs, "ACPI_NVS"});
    layout.regions.push_back(
        MemoryRegion{PhysRange{Platform::SMRAM_BASE,
                               Platform::SMRAM_END - Platform::SMRAM_BASE},
                     RegionType::Smram, "SMRAM/TSEG"});
    layout.regions.push_back(
        MemoryRegion{PhysRange{Platform::MMIO_BASE,
                               Platform::MMIO_END - Platform::MMIO_BASE},
                     RegionType::Mmio, "PCIe/SPI MMIO"});
    return layout;
}

struct FmpItemSpec {
    std::uint32_t update_image_index = 1;
    std::uint32_t payload_size = 64;
    std::uint32_t vendor_code_bytes = 0;
    std::uint32_t header_version = 1;
};

struct FmpBuildResult {
    std::vector<std::uint8_t> bytes;
    std::uint32_t header_size =
        static_cast<std::uint32_t>(CAPSULE_HEADER_SIZE);
};

inline FmpBuildResult build_fmp_capsule(
    std::uint32_t flags,
    const std::vector<FmpItemSpec>& items,
    std::uint32_t driver_count = 0) {
    const std::uint32_t payload_count =
        static_cast<std::uint32_t>(items.size());
    const std::uint32_t total_count = driver_count + payload_count;

    std::uint32_t cursor =
        static_cast<std::uint32_t>(CAPSULE_HEADER_SIZE);
    const std::uint32_t fmp_header_size = 8u + (total_count * 4u);
    const std::uint32_t fmp_header_offset = cursor;
    cursor += fmp_header_size;

    std::vector<std::uint32_t> offsets;
    offsets.reserve(total_count);
    for (std::uint32_t index = 0; index < total_count; ++index) {
        offsets.push_back(cursor);
        const FmpItemSpec& spec =
            index < driver_count ? FmpItemSpec{0, 48}
                                 : items[index - driver_count];
        const std::uint32_t image_header_size =
            spec.header_version == 2u ? 40u : 32u;
        cursor += image_header_size + spec.vendor_code_bytes +
                  spec.payload_size;
    }
    const std::uint32_t total_size = cursor;

    std::vector<std::uint8_t> bytes(total_size, 0u);
    const Guid guid = fmp_capsule_guid();
    std::memcpy(bytes.data(), guid.bytes, 16);
    put_le32(bytes.data() + 16,
             static_cast<std::uint32_t>(CAPSULE_HEADER_SIZE));
    put_le32(bytes.data() + 20, flags);
    put_le32(bytes.data() + 24, total_size);

    put_le32(bytes.data() + fmp_header_offset, 1u);
    put_le16(bytes.data() + fmp_header_offset + 4,
             static_cast<std::uint16_t>(driver_count));
    put_le16(bytes.data() + fmp_header_offset + 6,
             static_cast<std::uint16_t>(payload_count));
    for (std::uint32_t index = 0; index < total_count; ++index) {
        put_le32(bytes.data() + fmp_header_offset + 8u + (index * 4u),
                 offsets[index]);
    }

    for (std::uint32_t index = 0; index < total_count; ++index) {
        const FmpItemSpec& spec =
            index < driver_count ? FmpItemSpec{0, 48}
                                 : items[index - driver_count];
        const std::uint32_t offset = offsets[index];
        const std::uint32_t image_header_size =
            spec.header_version == 2u ? 40u : 32u;
        const std::uint32_t item_total =
            image_header_size + spec.vendor_code_bytes +
            spec.payload_size;
        put_le32(bytes.data() + offset, spec.header_version);
        put_le32(bytes.data() + offset + 4, item_total);
        std::memcpy(bytes.data() + offset + 8, guid.bytes, 16);
        put_le32(bytes.data() + offset + 24, spec.vendor_code_bytes);
        if (spec.header_version == 2u) {
            put_le64(bytes.data() + offset + 32, 0u);
        }
        for (std::uint32_t fill = image_header_size;
             fill < item_total; ++fill) {
            bytes[offset + fill] =
                static_cast<std::uint8_t>((fill + index) & 0xFFu);
        }
    }

    FmpBuildResult result;
    result.bytes = std::move(bytes);
    result.header_size = static_cast<std::uint32_t>(CAPSULE_HEADER_SIZE);
    return result;
}

inline std::vector<std::uint8_t> build_plain_capsule(
    const Guid& guid,
    std::uint32_t flags,
    std::uint32_t image_size,
    std::uint32_t header_size =
        static_cast<std::uint32_t>(CAPSULE_HEADER_SIZE)) {
    std::vector<std::uint8_t> bytes(image_size, 0xCCu);
    std::memcpy(bytes.data(), guid.bytes, 16);
    put_le32(bytes.data() + 16, header_size);
    put_le32(bytes.data() + 20, flags);
    put_le32(bytes.data() + 24, image_size);
    return bytes;
}

}  // namespace test_support
