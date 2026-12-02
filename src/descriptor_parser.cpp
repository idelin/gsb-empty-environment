#include "ffa_verify/descriptor.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <set>
#include <utility>
#include <vector>

namespace ffa_verify {

namespace {

bool checked_add_u64(uint64_t left, uint64_t right, uint64_t& result) noexcept {
    return !__builtin_add_overflow(left, right, &result);
}

bool checked_mul_u64(uint64_t left, uint64_t right, uint64_t& result) noexcept {
    return !__builtin_mul_overflow(left, right, &result);
}

class LittleEndianReader {
public:
    LittleEndianReader(const uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    bool read_u8(uint64_t offset, uint8_t& value) const {
        if (!has_bytes(offset, 1U)) return false;
        value = data_[static_cast<std::size_t>(offset)];
        return true;
    }

    bool read_u16(uint64_t offset, uint16_t& value) const {
        if (!has_bytes(offset, 2U)) return false;
        value = static_cast<uint16_t>(
            static_cast<uint16_t>(data_[static_cast<std::size_t>(offset)]) |
            static_cast<uint16_t>(
                static_cast<uint16_t>(data_[static_cast<std::size_t>(offset + 1U)]) << 8));
        return true;
    }

    bool read_u32(uint64_t offset, uint32_t& value) const {
        if (!has_bytes(offset, 4U)) return false;
        value = static_cast<uint32_t>(data_[static_cast<std::size_t>(offset)]) |
                (static_cast<uint32_t>(data_[static_cast<std::size_t>(offset + 1U)]) << 8) |
                (static_cast<uint32_t>(data_[static_cast<std::size_t>(offset + 2U)]) << 16) |
                (static_cast<uint32_t>(data_[static_cast<std::size_t>(offset + 3U)]) << 24);
        return true;
    }

    bool read_u64(uint64_t offset, uint64_t& value) const {
        if (!has_bytes(offset, 8U)) return false;
        value = 0;
        for (unsigned byte = 0; byte < 8U; ++byte) {
            value |= static_cast<uint64_t>(
                         data_[static_cast<std::size_t>(offset + byte)])
                     << (byte * 8U);
        }
        return true;
    }

    uint64_t size() const noexcept { return static_cast<uint64_t>(size_); }

private:
    bool has_bytes(uint64_t offset, uint64_t length) const {
        uint64_t end = 0;
        if (!checked_add_u64(offset, length, end)) return false;
        return end <= static_cast<uint64_t>(size_);
    }

    const uint8_t* data_;
    std::size_t size_;
};

Status invalid(ErrorCode code, std::string detail) {
    return Status::failure(code, std::move(detail));
}

Status validate_attributes_value(uint16_t attributes,
                               const VerificationPolicy& policy) {
    if (policy.strict_reserved_fields &&
        (attributes & kMemoryAttributeReservedMask) != 0) {
        return invalid(ErrorCode::ReservedBitsSet,
                       "attribute reserved bits are MBZ: 0x" +
                           std::to_string(static_cast<unsigned>(attributes)));
    }
    if (policy.reject_ns_attribute &&
        (attributes & kMemoryAttributeNs) != 0) {
        return invalid(ErrorCode::InvalidMemoryAttributes,
                       "NS memory attribute is not permitted for this sender");
    }

    const uint8_t share_domain = attributes & kMemoryAttributeShareMask;
    if (share_domain == 0x01U) {
        return invalid(ErrorCode::InvalidMemoryAttributes,
                       "reserved shareability encoding 0b01");
    }

    const uint8_t cache_field =
        static_cast<uint8_t>((attributes & kMemoryAttributeCacheMask) >>
                             kMemoryAttributeCacheShift);
    const bool normal_type =
        (attributes & kMemoryAttributeNormalType) == kMemoryAttributeNormalType;
    if (normal_type && cache_field == 0U) {
        return invalid(ErrorCode::InvalidMemoryAttributes,
                       "normal memory cacheability encoding 0b00 is reserved");
    }

    return Status::success();
}

Status validate_flags_value(uint32_t flags,
                           bool check_transaction_type,
                           TransactionKind expected_kind,
                           const VerificationPolicy& policy) {
    if (policy.strict_reserved_fields &&
        (flags & kTransactionFlagsReservedMask) != 0) {
        return invalid(ErrorCode::ReservedBitsSet,
                       "transaction flag reserved bits are nonzero");
    }

    if (policy.validate_transaction_type_in_flags) {
        const uint8_t type = static_cast<uint8_t>(
            flags & static_cast<uint32_t>(kTransactionTypeMask));
        const bool known_type = type == kTransactionTypeShare ||
                                type == kTransactionTypeLend ||
                                type == kTransactionTypeDonate;
        if (!known_type) {
            return invalid(ErrorCode::InvalidTransactionFlags,
                           "unknown transaction type encoding in flags");
        }

        if (check_transaction_type) {
            const uint8_t expected =
                expected_kind == TransactionKind::Share ? kTransactionTypeShare :
                expected_kind == TransactionKind::Lend  ? kTransactionTypeLend :
                                                          kTransactionTypeDonate;
            if (type != static_cast<uint8_t>(expected)) {
                return invalid(ErrorCode::TransactionTypeMismatch,
                               "descriptor flags type does not match the FF-A operation");
            }
        }
    }

    return Status::success();
}

Status validate_permission(const AccessPermission& permission) {
    if (permission.data_raw < kDataAccessNone ||
        permission.data_raw > kDataAccessReadWrite) {
        return invalid(ErrorCode::InvalidAccessPermission,
                       "reserved data-access encoding");
    }
    if (permission.data_raw == kDataAccessNone) {
        return invalid(ErrorCode::InvalidAccessPermission,
                       "endpoint access has no data permission");
    }
    if ((permission.flags_raw &
         static_cast<uint8_t>(~kAccessFlagsKnownMask)) != 0) {
        return invalid(ErrorCode::ReservedBitsSet,
                       "access-permission flag reserved bits are nonzero");
    }
    if (permission.data_raw == kDataAccessReadWrite && permission.executable) {
        return invalid(ErrorCode::WriteExecuteCombination,
                       "read-write and executable permission combination is forbidden");
    }
    return Status::success();
}

struct Interval {
    uint64_t start;
    uint64_t end;
    std::size_t index;
};

Status validate_composite_region(const CompositeRegion& region) {
    if (region.total_page_count == 0U) {
        return invalid(ErrorCode::PageCountMismatch,
                       "composite total page count is zero");
    }
    if (region.ranges.size() != static_cast<std::size_t>(region.range_count)) {
        return invalid(ErrorCode::PageCountMismatch,
                       "decoded range count does not match descriptor count");
    }
    if (region.reserved != 0U) {
        return invalid(ErrorCode::ReservedBitsSet,
                       "composite reserved field is nonzero");
    }

    std::vector<Interval> intervals;
    intervals.reserve(region.ranges.size());
    uint64_t page_sum = 0;

    for (std::size_t index = 0; index < region.ranges.size(); ++index) {
        const AddressRange& range = region.ranges[index];
        if (range.reserved != 0U) {
            return invalid(ErrorCode::ReservedBitsSet,
                           "address-range reserved field is nonzero");
        }
        if ((range.base_address & kPageMask) != 0U) {
            return invalid(ErrorCode::InvalidPageAlignment,
                           "address range base is not 4 KiB aligned");
        }
        if (range.page_count == 0U) {
            return invalid(ErrorCode::ZeroPageCount,
                           "address range page count is zero");
        }

        uint64_t page_bytes = 0;
        if (!checked_mul_u64(static_cast<uint64_t>(range.page_count),
                            static_cast<uint64_t>(kPageSize), page_bytes)) {
            return invalid(ErrorCode::OffsetOverflow,
                           "page-count to byte-size multiplication overflow");
        }

        uint64_t end_address = 0;
        if (!checked_add_u64(range.base_address, page_bytes, end_address) ||
            end_address < range.base_address) {
            return invalid(ErrorCode::AddressWrap,
                           "address range wraps the 64-bit physical address space");
        }

        if (!checked_add_u64(page_sum, static_cast<uint64_t>(range.page_count),
                             page_sum)) {
            return invalid(ErrorCode::OffsetOverflow,
                           "total page sum overflow");
        }
        intervals.push_back({range.base_address, end_address, index});
    }

    std::sort(intervals.begin(), intervals.end(),
              [](const Interval& left, const Interval& right) {
                  if (left.start != right.start) return left.start < right.start;
                  return left.end < right.end;
              });

    for (std::size_t index = 1; index < intervals.size(); ++index) {
        const Interval& previous = intervals[index - 1U];
        const Interval& current = intervals[index];
        if (current.start < previous.end) {
            return invalid(ErrorCode::OverlappingRanges,
                           "address ranges " +
                               std::to_string(previous.index) + " and " +
                               std::to_string(current.index) + " overlap");
        }
    }

    if (page_sum != static_cast<uint64_t>(region.total_page_count)) {
        return invalid(ErrorCode::PageCountMismatch,
                       "sum of range page counts (" + std::to_string(page_sum) +
                           ") != composite page_count (" +
                           std::to_string(region.total_page_count) + ")");
    }

    return Status::success();
}

Status parse_composite_region(const LittleEndianReader& reader,
                             uint32_t offset,
                             const VerificationPolicy& policy,
                             CompositeRegion& region) {
    const uint64_t composite_offset = static_cast<uint64_t>(offset);

    if (!reader.read_u32(composite_offset + kCompositeOffsetTotalPageCount,
                        region.total_page_count) ||
        !reader.read_u32(composite_offset + kCompositeOffsetRangeCount,
                        region.range_count) ||
        !reader.read_u64(composite_offset + kCompositeOffsetReserved,
                        region.reserved)) {
        return invalid(ErrorCode::CompositeHeaderOutOfBounds,
                       "composite region header exceeds input buffer");
    }

    uint64_t array_start = 0;
    if (!checked_add_u64(composite_offset, kCompositeHeaderWireSize,
                         array_start)) {
        return invalid(ErrorCode::OffsetOverflow,
                       "composite range array offset overflow");
    }

    uint64_t array_bytes = 0;
    if (!checked_mul_u64(static_cast<uint64_t>(region.range_count),
                        kAddressRangeWireSize, array_bytes)) {
        return invalid(ErrorCode::OffsetOverflow,
                       "composite range array size overflow");
    }

    uint64_t array_end = 0;
    if (!checked_add_u64(array_start, array_bytes, array_end) ||
        array_end > reader.size()) {
        return invalid(ErrorCode::AddressRangeArrayOutOfBounds,
                       "composite address range array exceeds input buffer");
    }

    region.ranges.reserve(region.range_count);
    for (uint32_t index = 0; index < region.range_count; ++index) {
        const uint64_t range_offset =
            array_start + static_cast<uint64_t>(index) * kAddressRangeWireSize;
        AddressRange range;
        if (!reader.read_u64(range_offset + kAddressRangeOffsetBase,
                            range.base_address) ||
            !reader.read_u32(range_offset + kAddressRangeOffsetPageCount,
                            range.page_count) ||
            !reader.read_u32(range_offset + kAddressRangeOffsetReserved,
                            range.reserved)) {
            return invalid(ErrorCode::AddressRangeArrayOutOfBounds,
                           "address range entry exceeds input buffer");
        }
        region.ranges.push_back(range);
    }

    if (policy.strict_reserved_fields && region.reserved != 0U) {
        return invalid(ErrorCode::ReservedBitsSet,
                       "composite reserved field is nonzero");
    }

    return validate_composite_region(region);
}

Status validate_transaction_structure(const MemoryTransaction& transaction,
                                      TransactionKind kind,
                                      const VerificationPolicy& policy) {
    Status attributes_status =
        validate_attributes_value(transaction.attributes, policy);
    if (!attributes_status.ok()) return attributes_status;

    Status flags_status =
        validate_flags_value(transaction.flags, true, kind, policy);
    if (!flags_status.ok()) return flags_status;

    if (transaction.endpoints.empty()) {
        return invalid(ErrorCode::EmptyEndpointSet,
                       "memory transaction has no endpoint access descriptors");
    }
    if (kind == TransactionKind::Donate && transaction.endpoints.size() != 1U) {
        return invalid(ErrorCode::DonateRequiresSingleEndpoint,
                       "FFA_MEM_DONATE requires exactly one receiver");
    }

    std::set<uint16_t> endpoint_ids;
    for (const EndpointAccess& endpoint : transaction.endpoints) {
        Status permission_status = validate_permission(endpoint.permission);
        if (!permission_status.ok()) return permission_status;
        if (!endpoint_ids.insert(endpoint.permission.endpoint_id).second) {
            return invalid(ErrorCode::DuplicateEndpointId,
                           "endpoint id appears more than once in transaction");
        }
        Status region_status = validate_composite_region(endpoint.region);
        if (!region_status.ok()) return region_status;
    }

    return Status::success();
}

}  // namespace

bool AccessPermission::covers(const AccessPermission& requested) const noexcept {
    bool data_covers = false;
    switch (requested.data_access()) {
        case DataAccess::None:
            data_covers = true;
            break;
        case DataAccess::ReadOnly:
            data_covers = data_access() == DataAccess::ReadOnly ||
                         data_access() == DataAccess::ReadWrite;
            break;
        case DataAccess::ReadWrite:
            data_covers = data_access() == DataAccess::ReadWrite;
            break;
    }
    if (!data_covers) return false;
    if (requested.executable && !executable) return false;
    return true;
}

ParseResult parse_descriptor(const void* data, std::size_t size,
                            const VerificationPolicy& policy) {
    if (data == nullptr) {
        return {Status::failure(ErrorCode::NullBuffer,
                                "descriptor buffer pointer is null"), {}};
    }
    if (size < kHeaderWireSize) {
        return {Status::failure(
                    ErrorCode::BufferTooShort,
                    "FF-A v1.1 header requires 32 bytes, buffer has " +
                        std::to_string(size) + " bytes"),
                {}};
    }

    const auto* bytes = static_cast<const uint8_t*>(data);
    LittleEndianReader reader(bytes, size);
    MemoryTransaction transaction;

    if (!reader.read_u16(kHeaderOffsetSenderId, transaction.sender_id) ||
        !reader.read_u16(kHeaderOffsetAttributes, transaction.attributes) ||
        !reader.read_u32(kHeaderOffsetFlags, transaction.flags) ||
        !reader.read_u64(kHeaderOffsetHandle, transaction.handle) ||
        !reader.read_u64(kHeaderOffsetTag, transaction.tag) ||
        !reader.read_u32(kHeaderOffsetEndpointAccessSize,
                         transaction.endpoint_mem_access_size) ||
        !reader.read_u32(kHeaderOffsetEndpointCount, transaction.endpoint_count) ||
        !reader.read_u32(kHeaderOffsetEndpointOffset,
                         transaction.endpoint_offset) ||
        !reader.read_u32(kHeaderOffsetReserved36,
                         transaction.header_reserved_36) ||
        !reader.read_u64(kHeaderOffsetReserved40,
                         transaction.header_reserved_40)) {
        return {Status::failure(ErrorCode::InvalidHeader,
                                "failed to read fixed header fields"),
                {}};
    }

    Status attribute_status =
        validate_attributes_value(transaction.attributes, policy);
    if (!attribute_status.ok()) {
        return {std::move(attribute_status), {}};
    }

    Status flags_status =
        validate_flags_value(transaction.flags, false, TransactionKind::Share,
                             policy);
    if (!flags_status.ok()) {
        return {std::move(flags_status), {}};
    }
    if (policy.strict_reserved_fields &&
        (transaction.header_reserved_36 != 0U ||
         transaction.header_reserved_40 != 0U)) {
        return {Status::failure(ErrorCode::ReservedBitsSet,
                                "header reserved fields are nonzero"),
                {}};
    }

    if (transaction.endpoint_mem_access_size < kEndpointAccessWireSizeV11) {
        return {Status::failure(
                    ErrorCode::InvalidEndpointSize,
                    "endpoint_mem_access_size must be at least 16 for FF-A v1.1"),
                {}};
    }
    if (policy.require_exact_v11_endpoint_size &&
        transaction.endpoint_mem_access_size != kEndpointAccessWireSizeV11) {
        return {Status::failure(
                    ErrorCode::InvalidEndpointSize,
                    "FF-A v1.1 endpoint memory access descriptor size is 16"),
                {}};
    }
    if (transaction.endpoint_offset < kHeaderWireSize) {
        return {Status::failure(ErrorCode::OffsetOutOfBounds,
                                "endpoint array overlaps the fixed header"),
                {}};
    }
    if (policy.require_endpoint_offset_alignment &&
        (transaction.endpoint_offset % 16U) != 0U) {
        return {Status::failure(ErrorCode::InvalidEndpointOffsetAlignment,
                                "endpoint_offset must be 16-byte aligned"),
                {}};
    }

    uint64_t endpoint_array_bytes = 0;
    if (!checked_mul_u64(
            static_cast<uint64_t>(transaction.endpoint_count),
            static_cast<uint64_t>(transaction.endpoint_mem_access_size),
            endpoint_array_bytes)) {
        return {Status::failure(ErrorCode::OffsetOverflow,
                                "endpoint array size multiplication overflow"),
                {}};
    }

    uint64_t endpoint_array_end = 0;
    if (!checked_add_u64(static_cast<uint64_t>(transaction.endpoint_offset),
                         endpoint_array_bytes, endpoint_array_end) ||
        endpoint_array_end > reader.size()) {
        return {Status::failure(
                    ErrorCode::EndpointArrayOutOfBounds,
                    "endpoint descriptor array exceeds the input buffer"),
                {}};
    }

    transaction.endpoints.reserve(transaction.endpoint_count);
    std::set<uint16_t> endpoint_ids;
    for (uint32_t index = 0; index < transaction.endpoint_count; ++index) {
        uint64_t endpoint_offset = 0;
        if (!checked_add_u64(
                static_cast<uint64_t>(transaction.endpoint_offset),
                static_cast<uint64_t>(index) *
                    static_cast<uint64_t>(transaction.endpoint_mem_access_size),
                endpoint_offset)) {
            return {Status::failure(ErrorCode::OffsetOverflow,
                                    "endpoint descriptor offset overflow"),
                    {}};
        }

        EndpointAccess endpoint;
        endpoint.wire_offset = static_cast<std::size_t>(endpoint_offset);
        uint32_t permission_raw = 0;
        if (!reader.read_u32(endpoint_offset + kEndpointAccessOffsetPerm,
                             permission_raw) ||
            !reader.read_u32(endpoint_offset +
                                  kEndpointAccessOffsetCompositeOffset,
                              endpoint.composite_offset) ||
            !reader.read_u64(endpoint_offset + kEndpointAccessOffsetReserved,
                             endpoint.reserved)) {
            return {Status::failure(ErrorCode::EndpointArrayOutOfBounds,
                                    "endpoint descriptor entry exceeds buffer"),
                    {}};
        }

        endpoint.permission.raw = permission_raw;
        endpoint.permission.endpoint_id =
            static_cast<uint16_t>(permission_raw & kAccessPermEndpointMask);
        endpoint.permission.data_raw =
            static_cast<uint8_t>((permission_raw >> kAccessPermDataShift) &
                                 0xFFU);
        endpoint.permission.flags_raw =
            static_cast<uint8_t>((permission_raw >> kAccessPermFlagsShift) &
                                 0xFFU);
        endpoint.permission.executable =
            (endpoint.permission.flags_raw & kAccessFlagsExecute) != 0U;

        Status permission_status = validate_permission(endpoint.permission);
        if (!permission_status.ok()) {
            return {std::move(permission_status), {}};
        }
        if (!endpoint_ids.insert(endpoint.permission.endpoint_id).second) {
            return {Status::failure(ErrorCode::DuplicateEndpointId,
                                    "duplicate receiver endpoint id in array"),
                    {}};
        }
        if (policy.strict_reserved_fields && endpoint.reserved != 0U) {
            return {Status::failure(ErrorCode::ReservedBitsSet,
                                    "endpoint access descriptor reserved field is nonzero"),
                    {}};
        }

        Status composite_status = parse_composite_region(
            reader, endpoint.composite_offset, policy, endpoint.region);
        if (!composite_status.ok()) {
            return {std::move(composite_status), {}};
        }

        transaction.endpoints.push_back(std::move(endpoint));
    }

    return {Status::success(), std::move(transaction)};
}

Status verify_transaction(const MemoryTransaction& transaction,
                          TransactionKind kind,
                          const VerificationPolicy& policy) {
    if (kind != TransactionKind::Share && kind != TransactionKind::Lend &&
        kind != TransactionKind::Donate) {
        return Status::failure(ErrorCode::InvalidTransactionKind,
                                "unsupported FF-A memory transaction kind");
    }
    return validate_transaction_structure(transaction, kind, policy);
}

ParseResult parse_and_verify(const void* data, std::size_t size,
                            TransactionKind kind,
                            const VerificationPolicy& policy) {
    ParseResult parsed = parse_descriptor(data, size, policy);
    if (!parsed.ok()) return parsed;
    Status verified = verify_transaction(parsed.transaction, kind, policy);
    if (!verified.ok()) return {std::move(verified), {}};
    return parsed;
}

const char* transaction_kind_name(TransactionKind kind) noexcept {
    switch (kind) {
        case TransactionKind::Share: return "FFA_MEM_SHARE";
        case TransactionKind::Lend: return "FFA_MEM_LEND";
        case TransactionKind::Donate: return "FFA_MEM_DONATE";
    }
    return "UNKNOWN";
}

bool ranges_overlap(const std::vector<AddressRange>& left,
                    const std::vector<AddressRange>& right) noexcept {
    for (const AddressRange& left_range : left) {
        const uint64_t left_start = left_range.base_address;
        const uint64_t left_end =
            left_start + static_cast<uint64_t>(left_range.page_count) * kPageSize;
        for (const AddressRange& right_range : right) {
            const uint64_t right_start = right_range.base_address;
            const uint64_t right_end =
                right_start +
                static_cast<uint64_t>(right_range.page_count) * kPageSize;
            if (left_start < right_end && right_start < left_end) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace ffa_verify
