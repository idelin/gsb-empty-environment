#pragma once

#include "ffa_verify/descriptor.hpp"

#include <cstdint>
#include <vector>

namespace ffa_verify {

inline void put_u8(std::vector<uint8_t>& buffer, std::size_t offset,
                   uint8_t value) {
    buffer.at(offset) = value;
}

inline void put_u16_le(std::vector<uint8_t>& buffer, std::size_t offset,
                      uint16_t value) {
    buffer.at(offset) = static_cast<uint8_t>(value & 0xFFU);
    buffer.at(offset + 1U) = static_cast<uint8_t>((value >> 8) & 0xFFU);
}

inline void put_u32_le(std::vector<uint8_t>& buffer, std::size_t offset,
                      uint32_t value) {
    for (unsigned byte = 0; byte < 4U; ++byte) {
        buffer.at(offset + byte) =
            static_cast<uint8_t>((value >> (byte * 8U)) & 0xFFU);
    }
}

inline void put_u64_le(std::vector<uint8_t>& buffer, std::size_t offset,
                      uint64_t value) {
    for (unsigned byte = 0; byte < 8U; ++byte) {
        buffer.at(offset + byte) =
            static_cast<uint8_t>((value >> (byte * 8U)) & 0xFFU);
    }
}

struct EndpointSpec {
    uint16_t endpoint_id = 0x2001U;
    DataAccess data_access = DataAccess::ReadWrite;
    bool executable = false;
    std::vector<AddressRange> ranges = {AddressRange{0x80000000ULL, 1U, 0U}};
};

struct DescriptorSpec {
    uint16_t sender_id = 0x1000U;
    uint16_t attributes = kNormalWriteBackInnerAttributes;
    uint8_t control_flags = 0U;
    uint64_t handle = 0x5A5A0001ULL;
    uint64_t tag = 0x5441470000000001ULL;
    uint32_t endpoint_mem_access_size = kEndpointAccessWireSizeV11;
    std::vector<EndpointSpec> endpoints;
};

inline uint8_t transaction_type_flags(TransactionKind kind) noexcept {
    switch (kind) {
        case TransactionKind::Share: return kTransactionTypeShare;
        case TransactionKind::Lend: return kTransactionTypeLend;
        case TransactionKind::Donate: return kTransactionTypeDonate;
    }
    return 0U;
}

inline std::vector<uint8_t> build_descriptor(const DescriptorSpec& spec,
                                             TransactionKind kind) {
    const std::size_t endpoint_count = spec.endpoints.size();
    const std::size_t endpoint_array_offset = kHeaderWireSize;
    const std::size_t endpoint_array_bytes =
        endpoint_count * kEndpointAccessWireSizeV11;

    std::vector<std::size_t> composite_offsets(endpoint_count);
    std::size_t cursor = endpoint_array_offset + endpoint_array_bytes;
    for (std::size_t index = 0; index < endpoint_count; ++index) {
        composite_offsets[index] = cursor;
        const EndpointSpec& endpoint = spec.endpoints[index];
        cursor += kCompositeHeaderWireSize +
                  endpoint.ranges.size() * kAddressRangeWireSize;
    }

    std::vector<uint8_t> buffer(cursor, 0U);

    put_u16_le(buffer, kHeaderOffsetSenderId, spec.sender_id);
    put_u16_le(buffer, kHeaderOffsetAttributes, spec.attributes);
    put_u32_le(buffer, kHeaderOffsetFlags,
               static_cast<uint32_t>(transaction_type_flags(kind)) |
                   static_cast<uint32_t>(spec.control_flags &
                                         kTransactionFlagsControlMask));
    put_u64_le(buffer, kHeaderOffsetHandle, spec.handle);
    put_u64_le(buffer, kHeaderOffsetTag, spec.tag);
    put_u32_le(buffer, kHeaderOffsetEndpointAccessSize,
               spec.endpoint_mem_access_size);
    put_u32_le(buffer, kHeaderOffsetEndpointCount,
               static_cast<uint32_t>(endpoint_count));
    put_u32_le(buffer, kHeaderOffsetEndpointOffset,
               static_cast<uint32_t>(endpoint_array_offset));

    for (std::size_t index = 0; index < endpoint_count; ++index) {
        const EndpointSpec& endpoint = spec.endpoints[index];
        const std::size_t endpoint_offset =
            endpoint_array_offset + index * kEndpointAccessWireSizeV11;

        const uint32_t permission_raw =
            static_cast<uint32_t>(endpoint.endpoint_id) |
            (static_cast<uint32_t>(
                 static_cast<uint8_t>(endpoint.data_access))
             << kAccessPermDataShift) |
            (static_cast<uint32_t>(endpoint.executable ? kAccessFlagsExecute : 0U)
             << kAccessPermFlagsShift);
        put_u32_le(buffer, endpoint_offset + kEndpointAccessOffsetPerm,
                   permission_raw);
        put_u32_le(buffer,
                   endpoint_offset + kEndpointAccessOffsetCompositeOffset,
                   static_cast<uint32_t>(composite_offsets[index]));
        put_u64_le(buffer, endpoint_offset + kEndpointAccessOffsetReserved, 0U);

        const std::size_t composite_offset = composite_offsets[index];
        uint32_t total_pages = 0U;
        for (const AddressRange& range : endpoint.ranges) {
            total_pages += range.page_count;
        }
        put_u32_le(buffer, composite_offset + kCompositeOffsetTotalPageCount,
                   total_pages);
        put_u32_le(buffer, composite_offset + kCompositeOffsetRangeCount,
                   static_cast<uint32_t>(endpoint.ranges.size()));
        put_u64_le(buffer, composite_offset + kCompositeOffsetReserved, 0U);

        for (std::size_t range_index = 0;
             range_index < endpoint.ranges.size(); ++range_index) {
            const AddressRange& range = endpoint.ranges[range_index];
            const std::size_t range_offset =
                composite_offset + kCompositeHeaderWireSize +
                range_index * kAddressRangeWireSize;
            put_u64_le(buffer, range_offset + kAddressRangeOffsetBase,
                       range.base_address);
            put_u32_le(buffer, range_offset + kAddressRangeOffsetPageCount,
                       range.page_count);
            put_u32_le(buffer, range_offset + kAddressRangeOffsetReserved,
                       range.reserved);
        }
    }

    return buffer;
}

}  // namespace ffa_verify
