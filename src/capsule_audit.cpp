#include "capsule_audit/capsule_audit.hpp"

#include <algorithm>
#include <array>

namespace capsule_audit {

namespace {

struct EfiCapsuleHeader {
    Guid guid{};
    std::uint32_t header_size = 0;
    std::uint32_t flags = 0;
    std::uint32_t image_size = 0;
};

constexpr std::uint32_t FMP_HEADER_VERSION = 1u;
constexpr std::uint64_t FMP_HEADER_FIXED_SIZE = 8u;
constexpr std::uint64_t FMP_IMAGE_HEADER_V1_SIZE = 32u;
constexpr std::uint64_t FMP_IMAGE_HEADER_V2_SIZE = 40u;

}  // namespace

GatheredStream::GatheredStream(const IPhysicalMemory& memory,
                               const std::vector<SgBlock>& blocks,
                               std::uint64_t total_bytes)
    : memory_(memory), blocks_(blocks), total_bytes_(total_bytes) {
    logical_starts_.reserve(blocks_.size() + 1);
    std::uint64_t cursor = 0;
    logical_starts_.push_back(cursor);
    for (const SgBlock& block : blocks_) {
        cursor += block.range.length;
        logical_starts_.push_back(cursor);
    }
}

bool GatheredStream::read(std::uint64_t logical_offset,
                          std::size_t size,
                          std::uint8_t* output) const {
    if (size == 0) {
        return true;
    }
    if (output == nullptr) {
        return false;
    }
    PhysAddr logical_end = 0;
    if (!add_checked(logical_offset, static_cast<std::uint64_t>(size),
                     logical_end) ||
        logical_end > total_bytes_) {
        return false;
    }

    std::uint64_t remaining = static_cast<std::uint64_t>(size);
    std::uint64_t stream_cursor = logical_offset;
    std::uint8_t* output_cursor = output;

    while (remaining > 0) {
        std::size_t block_index = 0;
        while (block_index < blocks_.size() &&
               logical_starts_[block_index + 1] <= stream_cursor) {
            ++block_index;
        }
        if (block_index >= blocks_.size()) {
            return false;
        }

        const SgBlock& block = blocks_[block_index];
        const std::uint64_t block_logical_start =
            logical_starts_[block_index];
        const std::uint64_t offset_in_block =
            stream_cursor - block_logical_start;
        const std::uint64_t available =
            block.range.length - offset_in_block;
        const std::uint64_t chunk =
            remaining < available ? remaining : available;

        if (!memory_.read(block.range.base + offset_in_block,
                          static_cast<std::size_t>(chunk), output_cursor)) {
            return false;
        }

        stream_cursor += chunk;
        remaining -= chunk;
        output_cursor += static_cast<std::size_t>(chunk);
    }
    return true;
}

bool GatheredStream::reassemble(std::vector<std::uint8_t>& output) const {
    output.assign(static_cast<std::size_t>(total_bytes_), 0u);
    return read(0, static_cast<std::size_t>(total_bytes_), output.data());
}

namespace {

bool validate_flags(std::uint32_t flags) {
    if ((flags & ~CAPSULE_FLAGS_DEFINED_MASK) != 0) {
        return false;
    }
    const std::uint32_t reset_dependent =
        CAPSULE_FLAGS_POPULATE_SYSTEM_TABLE | CAPSULE_FLAGS_INITIATE_RESET;
    if ((flags & reset_dependent) != 0 &&
        (flags & CAPSULE_FLAGS_PERSIST_ACROSS_RESET) == 0) {
        return false;
    }
    return true;
}

AuditStatus audit_fmp(const GatheredStream& stream,
                      std::uint64_t header_size,
                      std::uint64_t image_size,
                      std::uint32_t max_items,
                      CapsuleAuditReport& report) {
    std::array<std::uint8_t, static_cast<std::size_t>(FMP_HEADER_FIXED_SIZE)>
        fmp_raw{};
    if (!stream.read(header_size, fmp_raw.size(), fmp_raw.data())) {
        return AuditStatus::FmpHeaderInvalid;
    }

    const std::uint32_t version = load_le32(fmp_raw.data());
    if (version != FMP_HEADER_VERSION) {
        return AuditStatus::FmpHeaderInvalid;
    }

    const std::uint16_t driver_count = load_le16(fmp_raw.data() + 4);
    const std::uint16_t payload_count = load_le16(fmp_raw.data() + 6);
    const std::uint32_t total_count =
        static_cast<std::uint32_t>(driver_count) +
        static_cast<std::uint32_t>(payload_count);

    if (total_count == 0 || total_count > max_items) {
        return AuditStatus::FmpHeaderInvalid;
    }

    std::uint64_t offset_array_size = 0;
    if (!add_checked(FMP_HEADER_FIXED_SIZE,
                     static_cast<std::uint64_t>(total_count) * 4ull,
                     offset_array_size) ||
        header_size + offset_array_size > image_size) {
        return AuditStatus::FmpHeaderInvalid;
    }

    std::vector<std::uint32_t> offsets(total_count);
    std::array<std::uint8_t, 4> offset_raw{};
    for (std::uint32_t index = 0; index < total_count; ++index) {
        const std::uint64_t offset_field_position =
            header_size + FMP_HEADER_FIXED_SIZE +
            (static_cast<std::uint64_t>(index) * 4ull);
        if (!stream.read(offset_field_position, offset_raw.size(),
                         offset_raw.data())) {
            return AuditStatus::FmpHeaderInvalid;
        }
        const std::uint32_t offset = load_le32(offset_raw.data());
        const std::uint64_t offset64 = static_cast<std::uint64_t>(offset);
        if (offset64 < header_size + offset_array_size ||
            offset64 >= image_size) {
            return AuditStatus::FmpItemOffsetOutOfRange;
        }
        if (index > 0 &&
            offset64 <= static_cast<std::uint64_t>(offsets[index - 1])) {
            return AuditStatus::FmpItemOffsetOutOfRange;
        }
        offsets[index] = offset;
    }

    std::vector<PhysRange> item_ranges;
    item_ranges.reserve(total_count);

    for (std::uint32_t index = 0; index < total_count; ++index) {
        const std::uint64_t item_offset =
            static_cast<std::uint64_t>(offsets[index]);

        std::array<std::uint8_t, 4> version_raw{};
        if (!stream.read(item_offset, version_raw.size(),
                         version_raw.data())) {
            return AuditStatus::FmpItemHeaderOutOfRange;
        }
        const std::uint32_t image_header_version =
            load_le32(version_raw.data());
        if (image_header_version != FMP_HEADER_VERSION &&
            image_header_version != 2u) {
            return AuditStatus::FmpItemHeaderOutOfRange;
        }

        std::uint64_t image_header_size =
            image_header_version == 2u ? FMP_IMAGE_HEADER_V2_SIZE
                                       : FMP_IMAGE_HEADER_V1_SIZE;

        std::array<std::uint8_t,
                   static_cast<std::size_t>(FMP_IMAGE_HEADER_V2_SIZE)>
            image_header_raw{};
        if (!stream.read(item_offset,
                         static_cast<std::size_t>(image_header_size),
                         image_header_raw.data())) {
            return AuditStatus::FmpItemHeaderOutOfRange;
        }

        const std::uint64_t image_size_value =
            static_cast<std::uint64_t>(
                load_le32(image_header_raw.data() + 4));
        const std::uint32_t update_image_index =
            load_le32(image_header_raw.data() + 12);
        const std::uint64_t vendor_bytes =
            static_cast<std::uint64_t>(
                load_le32(image_header_raw.data() + 24));

        PhysAddr vendor_end = 0;
        if (!add_checked(item_offset + image_header_size, vendor_bytes,
                         vendor_end) ||
            vendor_end > image_size) {
            return AuditStatus::FmpItemHeaderOutOfRange;
        }

        if (image_size_value == 0) {
            return AuditStatus::FmpItemHeaderOutOfRange;
        }

        PhysAddr item_end = 0;
        if (!add_checked(item_offset, image_size_value, item_end) ||
            item_end > image_size) {
            return AuditStatus::FmpItemHeaderOutOfRange;
        }

        PhysRange item_range{item_offset, image_size_value};
        for (const PhysRange& existing : item_ranges) {
            if (ranges_overlap(item_range, existing)) {
                return AuditStatus::FmpItemsOverlap;
            }
        }

        item_ranges.push_back(item_range);
        report.fmp_items.push_back(FmpItemRecord{
            index, item_offset, item_range, image_header_version,
            image_size_value, update_image_index});
    }

    return AuditStatus::Ok;
}

}  // namespace

CapsuleAuditReport audit_capsule(const IPhysicalMemory& memory,
                                 const SgWalkResult& walk,
                                 const std::vector<Guid>& allowed_guids,
                                 const AuditPolicy& policy) {
    CapsuleAuditReport report;
    GatheredStream stream(memory, walk.data_blocks, walk.total_bytes);

    if (allowed_guids.empty() || walk.data_blocks.empty()) {
        report.status = AuditStatus::InvalidArgument;
        return report;
    }

    if (stream.size() < CAPSULE_HEADER_SIZE) {
        report.status = AuditStatus::CapsuleTooSmall;
        return report;
    }

    std::array<std::uint8_t, static_cast<std::size_t>(CAPSULE_HEADER_SIZE)>
        header_raw{};
    if (!stream.read(0, header_raw.size(), header_raw.data())) {
        report.status = AuditStatus::CapsuleHeaderInvalid;
        return report;
    }

    EfiCapsuleHeader header;
    for (std::size_t index = 0; index < 16; ++index) {
        header.guid.bytes[index] = header_raw[index];
    }
    header.header_size = load_le32(header_raw.data() + 16);
    header.flags = load_le32(header_raw.data() + 20);
    header.image_size = load_le32(header_raw.data() + 24);

    report.capsule_guid = header.guid;
    report.flags = header.flags;
    report.header_size = header.header_size;
    report.capsule_image_size = static_cast<std::uint64_t>(header.image_size);

    if (stream.size() != static_cast<std::uint64_t>(header.image_size) ||
        header.image_size < CAPSULE_HEADER_SIZE) {
        report.status = AuditStatus::CapsuleSizeMismatch;
        return report;
    }

    if (header.header_size < CAPSULE_HEADER_SIZE ||
        static_cast<std::uint64_t>(header.header_size) >
            static_cast<std::uint64_t>(header.image_size)) {
        report.status = AuditStatus::CapsuleHeaderInvalid;
        return report;
    }

    bool guid_allowed = false;
    for (const Guid& allowed : allowed_guids) {
        if (allowed == header.guid) {
            guid_allowed = true;
            break;
        }
    }
    if (!guid_allowed) {
        report.status = AuditStatus::CapsuleGuidUnauthorized;
        return report;
    }

    if (!validate_flags(header.flags)) {
        report.status = AuditStatus::CapsuleFlagsInvalid;
        return report;
    }

    if (header.guid == fmp_capsule_guid()) {
        report.is_fmp_capsule = true;
        report.status = audit_fmp(stream,
                                  static_cast<std::uint64_t>(
                                      header.header_size),
                                  static_cast<std::uint64_t>(
                                      header.image_size),
                                  policy.max_fmp_items,
                                  report);
        return report;
    }

    report.status = AuditStatus::Ok;
    return report;
}

}  // namespace capsule_audit
