#pragma once

#include "ffa_verify/error.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ffa_verify {

inline constexpr uint32_t kPageSize = 4096U;
inline constexpr uint64_t kPageMask = static_cast<uint64_t>(kPageSize) - 1U;

// Explicit little-endian wire offsets for the FF-A v1.1 memory transaction
// descriptor (the 48-byte ffa_mtd layout). Multi-byte fields are read with
// checked accessors; the parser never casts the untrusted buffer to a struct.
inline constexpr std::size_t kHeaderWireSize = 48U;
inline constexpr std::size_t kHeaderOffsetSenderId = 0U;
inline constexpr std::size_t kHeaderOffsetAttributes = 2U;
inline constexpr std::size_t kHeaderOffsetFlags = 4U;
inline constexpr std::size_t kHeaderOffsetHandle = 8U;
inline constexpr std::size_t kHeaderOffsetTag = 16U;
inline constexpr std::size_t kHeaderOffsetEndpointAccessSize = 24U;
inline constexpr std::size_t kHeaderOffsetEndpointCount = 28U;
inline constexpr std::size_t kHeaderOffsetEndpointOffset = 32U;
inline constexpr std::size_t kHeaderOffsetReserved36 = 36U;
inline constexpr std::size_t kHeaderOffsetReserved40 = 40U;

// FF-A v1.1 Endpoint Memory Access Descriptor:
//   ffa_mem_access_perm (4) + composite_offset (4) + reserved (8).
inline constexpr std::size_t kEndpointAccessWireSizeV11 = 16U;
inline constexpr std::size_t kEndpointAccessOffsetPerm = 0U;
inline constexpr std::size_t kEndpointAccessOffsetCompositeOffset = 4U;
inline constexpr std::size_t kEndpointAccessOffsetReserved = 8U;

// ffa_composite_mem_region: total page count (4), range count (4),
// reserved (8), followed by ffa_mem_region_addr_range entries.
inline constexpr std::size_t kCompositeHeaderWireSize = 16U;
inline constexpr std::size_t kCompositeOffsetTotalPageCount = 0U;
inline constexpr std::size_t kCompositeOffsetRangeCount = 4U;
inline constexpr std::size_t kCompositeOffsetReserved = 8U;

// ffa_mem_region_addr_range: base address (8), page count (4), reserved (4).
inline constexpr std::size_t kAddressRangeWireSize = 16U;
inline constexpr std::size_t kAddressRangeOffsetBase = 0U;
inline constexpr std::size_t kAddressRangeOffsetPageCount = 8U;
inline constexpr std::size_t kAddressRangeOffsetReserved = 12U;

// ffa_mem_access_perm layout in little-endian wire order.
inline constexpr uint32_t kAccessPermEndpointMask = 0x0000FFFFU;
inline constexpr uint32_t kAccessPermDataShift = 16U;
inline constexpr uint32_t kAccessPermFlagsShift = 24U;
inline constexpr uint8_t kDataAccessNone = 0U;
inline constexpr uint8_t kDataAccessReadOnly = 1U;
inline constexpr uint8_t kDataAccessReadWrite = 2U;
inline constexpr uint8_t kAccessFlagsExecute = 0x01U;
inline constexpr uint8_t kAccessFlagsKnownMask = kAccessFlagsExecute;

// Memory transaction 32-bit flags word (FF-A v1.1 flags usage).
inline constexpr uint8_t kTransactionFlagClearBeforeMap = 0x01U;
inline constexpr uint8_t kTransactionFlagTimeSlice = 0x02U;
inline constexpr uint8_t kTransactionFlagClearAfterRelinquish = 0x04U;
inline constexpr uint8_t kTransactionFlagsControlMask = 0x07U;
inline constexpr uint8_t kTransactionTypeShift = 3U;
inline constexpr uint8_t kTransactionTypeMask = 0x18U;
inline constexpr uint8_t kTransactionTypeShare =
    static_cast<uint8_t>(1U << kTransactionTypeShift);
inline constexpr uint8_t kTransactionTypeLend =
    static_cast<uint8_t>(2U << kTransactionTypeShift);
inline constexpr uint8_t kTransactionTypeDonate =
    static_cast<uint8_t>(3U << kTransactionTypeShift);
inline constexpr uint32_t kTransactionFlagsKnownMask = 0x0000001FU;
inline constexpr uint32_t kTransactionFlagsReservedMask = 0xFFFFFFE0U;

// Table 10.18 memory region attributes encoding used by the reference
// implementations. Bit 7 is MBZ; bit 6 is the v1.1 NS attribute.
inline constexpr uint8_t kMemoryAttributeNs = 0x40U;
inline constexpr uint16_t kMemoryAttributeReservedMask = 0xFF80U;
inline constexpr uint8_t kMemoryAttributeShareMask = 0x03U;
inline constexpr uint8_t kMemoryAttributeShareNonShareable = 0x00U;
inline constexpr uint8_t kMemoryAttributeShareOuter = 0x02U;
inline constexpr uint8_t kMemoryAttributeShareInner = 0x03U;
inline constexpr uint8_t kMemoryAttributeCacheShift = 2U;
inline constexpr uint8_t kMemoryAttributeCacheMask = 0x0CU;
inline constexpr uint8_t kMemoryAttributeCacheNonCacheable =
    static_cast<uint8_t>(1U << kMemoryAttributeCacheShift);
inline constexpr uint8_t kMemoryAttributeCacheWriteBack =
    static_cast<uint8_t>(3U << kMemoryAttributeCacheShift);
inline constexpr uint8_t kMemoryAttributeNormalType = 0x20U;
inline constexpr uint8_t kNormalWriteBackInnerAttributes = 0x2FU;

enum class TransactionKind : uint8_t {
    Share = 0,
    Lend = 1,
    Donate = 2
};

enum class DataAccess : uint8_t {
    None = kDataAccessNone,
    ReadOnly = kDataAccessReadOnly,
    ReadWrite = kDataAccessReadWrite
};

struct AccessPermission {
    uint16_t endpoint_id = 0;
    uint8_t data_raw = kDataAccessNone;
    uint8_t flags_raw = 0;
    bool executable = false;
    uint32_t raw = 0;

    DataAccess data_access() const noexcept {
        return static_cast<DataAccess>(data_raw);
    }

    bool covers(const AccessPermission& requested) const noexcept;
};

struct AddressRange {
    uint64_t base_address = 0;
    uint32_t page_count = 0;
    uint32_t reserved = 0;
};

struct CompositeRegion {
    uint32_t total_page_count = 0;
    uint32_t range_count = 0;
    uint64_t reserved = 0;
    std::vector<AddressRange> ranges;
};

struct EndpointAccess {
    AccessPermission permission;
    uint32_t composite_offset = 0;
    uint64_t reserved = 0;
    std::size_t wire_offset = 0;
    CompositeRegion region;
};

struct MemoryTransaction {
    uint16_t sender_id = 0;
    uint16_t attributes = 0;
    uint32_t flags = 0;
    uint64_t handle = 0;
    uint64_t tag = 0;
    uint32_t endpoint_mem_access_size = 0;
    uint32_t endpoint_count = 0;
    uint32_t endpoint_offset = 0;
    uint32_t header_reserved_36 = 0;
    uint64_t header_reserved_40 = 0;
    std::vector<EndpointAccess> endpoints;
};

struct VerificationPolicy {
    bool strict_reserved_fields = true;
    bool require_endpoint_offset_alignment = true;
    bool require_exact_v11_endpoint_size = true;
    bool validate_transaction_type_in_flags = true;
    bool reject_ns_attribute = false;
};

struct ParseResult {
    Status status;
    MemoryTransaction transaction;

    bool ok() const noexcept { return status.ok(); }
};

ParseResult parse_descriptor(const void* data, std::size_t size,
                            const VerificationPolicy& policy = {});

Status verify_transaction(const MemoryTransaction& transaction,
                          TransactionKind kind,
                          const VerificationPolicy& policy = {});

ParseResult parse_and_verify(const void* data, std::size_t size,
                            TransactionKind kind,
                            const VerificationPolicy& policy = {});

const char* transaction_kind_name(TransactionKind kind) noexcept;

bool ranges_overlap(const std::vector<AddressRange>& left,
                    const std::vector<AddressRange>& right) noexcept;

}  // namespace ffa_verify
