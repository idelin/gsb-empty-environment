#include "rmp_audit/rmp_entry.hpp"

namespace rmp_audit {

namespace {

std::uint32_t read_le_u32(const std::uint8_t* pointer) noexcept {
    std::uint32_t value = 0;
    for (unsigned int index = 0; index < 4; ++index) {
        value |= static_cast<std::uint32_t>(pointer[index]) << (index * 8U);
    }
    return value;
}

std::uint64_t read_le_u64(const std::uint8_t* pointer) noexcept {
    std::uint64_t value = 0;
    for (unsigned int index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(pointer[index]) << (index * 8U);
    }
    return value;
}

void write_le_u32(std::uint8_t* pointer, std::uint32_t value) noexcept {
    for (unsigned int index = 0; index < 4; ++index) {
        pointer[index] =
            static_cast<std::uint8_t>((value >> (index * 8U)) & 0xFFU);
    }
}

void write_le_u64(std::uint8_t* pointer, std::uint64_t value) noexcept {
    for (unsigned int index = 0; index < 8; ++index) {
        pointer[index] =
            static_cast<std::uint8_t>((value >> (index * 8U)) & 0xFFU);
    }
}

}  // namespace

bool is_2m_pfn_aligned(std::uint64_t pfn) noexcept {
    return (pfn % k4kFramesPer2m) == 0;
}

bool is_2m_gpa_aligned(std::uint64_t gpa) noexcept {
    return (gpa & (kPageSize2MiB - 1ULL)) == 0;
}

AuditResult validate_entry_shape(const RmpEntry& entry) {
    if (entry.assigned && entry.asid == 0) {
        return AuditResult::failure(RmpStatus::InvalidAsid,
                                    "assigned RMP entry carries reserved ASID 0");
    }

    if ((entry.gpa & (kPageSize4KiB - 1ULL)) != 0) {
        return AuditResult::failure(RmpStatus::GpaNotPageAligned,
                                    "GPA must be 4 KiB aligned");
    }

    for (std::uint8_t mask : entry.vmpl_perm) {
        const unsigned int defined =
            static_cast<unsigned int>(kVmplPermDefinedMask);
        if ((static_cast<unsigned int>(mask) & ~defined) != 0U) {
            return AuditResult::failure(
                RmpStatus::InvalidVmplPermissionMask,
                "VMPL permission nibble uses reserved bits");
        }
    }

    if (entry.page_size == PageSizeKind::Page2M) {
        if (!is_2m_gpa_aligned(entry.gpa)) {
            return AuditResult::failure(
                RmpStatus::GpaNotPageAligned,
                "2 MiB PageSize entry requires a 2 MiB aligned GPA");
        }
        if (!is_2m_pfn_aligned(entry.pfn)) {
            return AuditResult::failure(
                RmpStatus::HugePagePfnNotAligned,
                "2 MiB PageSize entry requires a PFN aligned to 512 4 KiB frames");
        }
    }

    return AuditResult::success();
}

AuditResult decode_rmp_entry(const std::uint8_t* bytes, std::size_t length,
                             std::uint64_t pfn, RmpEntry& out) {
    if (bytes == nullptr) {
        return AuditResult::failure(RmpStatus::InvalidCommand,
                                    "null RMP entry buffer");
    }
    if (length < kRmpEntryWireSize) {
        return AuditResult::failure(
            RmpStatus::BufferTooShort,
            "RMP entry buffer must contain at least 16 bytes");
    }

    const std::uint8_t flags = bytes[0];

    // Bits [7:5] of the flags byte are reserved MBZ.
    if ((flags & 0xE0U) != 0U) {
        return AuditResult::failure(RmpStatus::ReservedBitsSet,
                                    "reserved flags bits [7:5] are nonzero");
    }

    const std::uint8_t page_size_encoding =
        static_cast<std::uint8_t>((flags >> 1) & 0x03U);
    if (page_size_encoding > 1U) {
        return AuditResult::failure(
            RmpStatus::InvalidPageSizeEncoding,
            "PageSize encoding must be 0b00 (4 KiB) or 0b01 (2 MiB)");
    }

    const std::uint8_t vmpl_byte_0 = bytes[1];
    const std::uint8_t vmpl_byte_1 = bytes[2];

    if (bytes[3] != 0U) {
        return AuditResult::failure(RmpStatus::ReservedBitsSet,
                                    "reserved wire byte at offset 3 is nonzero");
    }

    const std::uint8_t permission_masks[kVmplCount] = {
        static_cast<std::uint8_t>(vmpl_byte_0 & 0x0FU),
        static_cast<std::uint8_t>((vmpl_byte_0 >> 4) & 0x0FU),
        static_cast<std::uint8_t>(vmpl_byte_1 & 0x0FU),
        static_cast<std::uint8_t>((vmpl_byte_1 >> 4) & 0x0FU),
    };

    for (std::uint8_t mask : permission_masks) {
        const std::uint8_t reserved_nibble_bits =
            static_cast<std::uint8_t>(~kVmplPermDefinedMask);
        if ((mask & reserved_nibble_bits) != 0U) {
            return AuditResult::failure(
                RmpStatus::ReservedBitsSet,
                "reserved bit inside a VMPL permission nibble is set");
        }
    }

    RmpEntry parsed;
    parsed.pfn = pfn;
    parsed.assigned = (flags & 0x01U) != 0U;
    parsed.page_size = (page_size_encoding == 1U) ? PageSizeKind::Page2M
                                                  : PageSizeKind::Page4K;
    parsed.immutable = (flags & 0x08U) != 0U;
    parsed.validated = (flags & 0x10U) != 0U;
    for (std::uint8_t vmpl = 0; vmpl < kVmplCount; ++vmpl) {
        parsed.vmpl_perm[vmpl] = permission_masks[vmpl];
    }
    parsed.asid = read_le_u32(bytes + 4);
    parsed.gpa = read_le_u64(bytes + 8);

    AuditResult shape = validate_entry_shape(parsed);
    if (!shape.ok()) {
        return shape;
    }

    out = parsed;
    return AuditResult::success();
}

AuditResult decode_rmp_entry(const RmpEntryWire& wire, std::uint64_t pfn,
                             RmpEntry& out) {
    return decode_rmp_entry(wire.data(), wire.size(), pfn, out);
}

AuditResult encode_rmp_entry(const RmpEntry& entry, RmpEntryWire& out) {
    AuditResult shape = validate_entry_shape(entry);
    if (!shape.ok()) {
        return shape;
    }

    RmpEntryWire wire{};
    std::uint8_t flags = 0;
    if (entry.assigned) {
        flags = static_cast<std::uint8_t>(flags | 0x01U);
    }
    flags = static_cast<std::uint8_t>(
        flags | (static_cast<std::uint8_t>(entry.page_size) << 1));
    if (entry.immutable) {
        flags = static_cast<std::uint8_t>(flags | 0x08U);
    }
    if (entry.validated) {
        flags = static_cast<std::uint8_t>(flags | 0x10U);
    }
    wire[0] = flags;

    wire[1] = static_cast<std::uint8_t>(
        (entry.vmpl_perm[0] & 0x0FU) |
        ((entry.vmpl_perm[1] & 0x0FU) << 4));
    wire[2] = static_cast<std::uint8_t>(
        (entry.vmpl_perm[2] & 0x0FU) |
        ((entry.vmpl_perm[3] & 0x0FU) << 4));
    wire[3] = 0;

    write_le_u32(wire.data() + 4, entry.asid);
    write_le_u64(wire.data() + 8, entry.gpa);

    out = wire;
    return AuditResult::success();
}

}  // namespace rmp_audit
