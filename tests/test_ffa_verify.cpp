#include "ffa_verify/ffa_verify.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace ffa_verify;

namespace {

int g_checks = 0;
int g_failures = 0;

constexpr ErrorCode EndpointArrayOutOfBounds = ErrorCode::EndpointArrayOutOfBounds;
constexpr ErrorCode InvalidEndpointOffsetAlignment =
    ErrorCode::InvalidEndpointOffsetAlignment;
constexpr ErrorCode CompositeHeaderOutOfBounds =
    ErrorCode::CompositeHeaderOutOfBounds;
constexpr ErrorCode PageCountMismatch = ErrorCode::PageCountMismatch;
constexpr ErrorCode ZeroPageCount = ErrorCode::ZeroPageCount;
constexpr ErrorCode AddressWrap = ErrorCode::AddressWrap;
constexpr ErrorCode OverlappingRanges = ErrorCode::OverlappingRanges;
constexpr ErrorCode InvalidPageAlignment = ErrorCode::InvalidPageAlignment;
constexpr ErrorCode WriteExecuteCombination = ErrorCode::WriteExecuteCombination;
constexpr ErrorCode ReservedBitsSet = ErrorCode::ReservedBitsSet;
constexpr ErrorCode InvalidMemoryAttributes = ErrorCode::InvalidMemoryAttributes;
constexpr ErrorCode TransactionTypeMismatch = ErrorCode::TransactionTypeMismatch;
constexpr ErrorCode EndpointNotAuthorized = ErrorCode::EndpointNotAuthorized;
constexpr ErrorCode TagMismatch = ErrorCode::TagMismatch;
constexpr ErrorCode PermissionSubsetViolation =
    ErrorCode::PermissionSubsetViolation;
constexpr ErrorCode HandleNotFound = ErrorCode::HandleNotFound;

void record_failure(const char* file, int line, const std::string& expression,
                    const std::string& detail = {}) {
    ++g_failures;
    std::cerr << "FAIL " << file << ':' << line << " [" << expression << ']';
    if (!detail.empty()) std::cerr << ' ' << detail;
    std::cerr << '\n';
}

#define FFA_EXPECT_TRUE(condition)                                                  \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(condition)) {                                                        \
            record_failure(__FILE__, __LINE__, #condition);                        \
        }                                                                          \
    } while (false)

#define FFA_EXPECT_FALSE(condition)                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if ((condition)) {                                                         \
            record_failure(__FILE__, __LINE__, "!(" #condition ")");               \
        }                                                                          \
    } while (false)

#define FFA_EXPECT_EQ(actual, expected)                                             \
    do {                                                                           \
        ++g_checks;                                                                \
        auto ffa_actual = (actual);                                                 \
        auto ffa_expected = (expected);                                             \
        if (!(ffa_actual == ffa_expected)) {                                       \
            record_failure(__FILE__, __LINE__, #actual " == " #expected,          \
                          std::string("actual=") + std::to_string(ffa_actual) +     \
                              " expected=" + std::to_string(ffa_expected));         \
        }                                                                          \
    } while (false)

#define FFA_EXPECT_NE(actual, expected)                                            \
    do {                                                                           \
        ++g_checks;                                                                \
        auto ffa_actual = (actual);                                                 \
        auto ffa_expected = (expected);                                             \
        if (ffa_actual == ffa_expected) {                                          \
            record_failure(__FILE__, __LINE__, #actual " != " #expected);          \
        }                                                                          \
    } while (false)

#define FFA_EXPECT_OK(status)                                                       \
    do {                                                                           \
        Status ffa_status = (status);                                              \
        ++g_checks;                                                                \
        if (!ffa_status.ok()) {                                                    \
            record_failure(__FILE__, __LINE__, "status.ok()",                      \
                          std::string(error_code_name(ffa_status.code)) + ": " +  \
                              ffa_status.detail);                                  \
        }                                                                          \
    } while (false)

#define FFA_EXPECT_ERROR(expected_code, status)                                      \
    do {                                                                           \
        Status ffa_status = (status);                                              \
        ++g_checks;                                                                \
        if (ffa_status.code != expected_code) {                                    \
            record_failure(__FILE__, __LINE__, "error code",                      \
                          std::string("expected ") +                               \
                              error_code_name(expected_code) + " got " +          \
                              error_code_name(ffa_status.code) + ": " +             \
                              ffa_status.detail);                                  \
        }                                                                          \
    } while (false)

EndpointSpec endpoint(uint16_t id, DataAccess access, bool executable,
                      uint64_t base, uint32_t pages) {
    EndpointSpec spec;
    spec.endpoint_id = id;
    spec.data_access = access;
    spec.executable = executable;
    spec.ranges = {{base, pages, 0U}};
    return spec;
}

DescriptorSpec make_spec(uint64_t handle, uint64_t tag,
                         std::vector<EndpointSpec> endpoints) {
    DescriptorSpec spec;
    spec.sender_id = 0x1000U;
    spec.attributes = kNormalWriteBackInnerAttributes;
    spec.handle = handle;
    spec.tag = tag;
    spec.endpoints = std::move(endpoints);
    return spec;
}

std::vector<uint8_t> make_bytes(TransactionKind kind, uint64_t handle,
                                uint64_t tag,
                                std::vector<EndpointSpec> endpoints) {
    return build_descriptor(make_spec(handle, tag, std::move(endpoints)), kind);
}

ParseResult parse_must_succeed(const std::vector<uint8_t>& bytes,
                               TransactionKind kind) {
    ParseResult result = parse_and_verify(bytes.data(), bytes.size(), kind);
    FFA_EXPECT_OK(result.status);
    return result;
}

void test_parse_valid_v11_fields() {
    std::cout << "test_parse_valid_v11_fields\n";
    const std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Share, 0x123456789ABCDEF0ULL, 0xFEDCBA9876543210ULL,
        {endpoint(0x2001U, DataAccess::ReadWrite, false, 0x80000000ULL, 2U)});

    ParseResult result = parse_descriptor(bytes.data(), bytes.size());
    FFA_EXPECT_OK(result.status);
    const MemoryTransaction& tx = result.transaction;

    FFA_EXPECT_EQ(tx.sender_id, 0x1000U);
    FFA_EXPECT_EQ(tx.attributes, kNormalWriteBackInnerAttributes);
    FFA_EXPECT_EQ(tx.flags, kTransactionTypeShare);
    FFA_EXPECT_EQ(tx.handle, 0x123456789ABCDEF0ULL);
    FFA_EXPECT_EQ(tx.tag, 0xFEDCBA9876543210ULL);
    FFA_EXPECT_EQ(tx.endpoint_mem_access_size,
                  static_cast<uint32_t>(kEndpointAccessWireSizeV11));
    FFA_EXPECT_EQ(tx.endpoint_count, 1U);
    FFA_EXPECT_EQ(tx.endpoint_offset,
                  static_cast<uint32_t>(kHeaderWireSize));
    FFA_EXPECT_EQ(tx.endpoints.size(), 1U);

    const EndpointAccess& ep = tx.endpoints[0];
    FFA_EXPECT_EQ(ep.permission.endpoint_id, 0x2001U);
    FFA_EXPECT_EQ(static_cast<uint8_t>(ep.permission.data_access()),
                  static_cast<uint8_t>(DataAccess::ReadWrite));
    FFA_EXPECT_FALSE(ep.permission.executable);
    FFA_EXPECT_EQ(ep.permission.raw,
                   0x00020000U | 0x00002001U);
    FFA_EXPECT_EQ(ep.composite_offset, 64U);
    FFA_EXPECT_EQ(ep.reserved, 0U);

    const CompositeRegion& region = ep.region;
    FFA_EXPECT_EQ(region.total_page_count, 2U);
    FFA_EXPECT_EQ(region.range_count, 1U);
    FFA_EXPECT_EQ(region.reserved, 0U);
    FFA_EXPECT_EQ(region.ranges.size(), 1U);
    FFA_EXPECT_EQ(region.ranges[0].base_address, 0x80000000ULL);
    FFA_EXPECT_EQ(region.ranges[0].page_count, 2U);
    FFA_EXPECT_EQ(region.ranges[0].reserved, 0U);

    VerificationPolicy strict;
    ParseResult verified = parse_and_verify(bytes.data(), bytes.size(),
                                            TransactionKind::Share, strict);
    FFA_EXPECT_OK(verified.status);
}

void test_share_multi_endpoint_lifecycle_and_reclaim_gate() {
    std::cout << "test_share_multi_endpoint_lifecycle_and_reclaim_gate\n";
    const uint64_t handle = 0x7001ULL;
    const uint64_t tag = 0x7002ULL;
    const uint16_t sender = 0x1000U;
    const std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Share, handle, tag,
        {endpoint(0x7101U, DataAccess::ReadWrite, false, 0xD0000000ULL, 1U),
         endpoint(0x7102U, DataAccess::ReadOnly, false, 0xD0000000ULL, 1U)});

    MemoryRegistry registry;
    SubmitOutcome submitted =
        registry.submit_bytes(bytes.data(), bytes.size(), TransactionKind::Share);
    FFA_EXPECT_OK(submitted.status);
    FFA_EXPECT_EQ(submitted.handle, handle);
    FFA_EXPECT_NE(registry.find(handle), nullptr);
    FFA_EXPECT_TRUE(registry.sender_access_allowed(handle));

    FFA_EXPECT_OK(registry.retrieve({handle, tag, 0x7101U,
                                     DataAccess::ReadWrite, false}));
    FFA_EXPECT_OK(registry.retrieve({handle, tag, 0x7102U,
                                     DataAccess::ReadOnly, false}));
    FFA_EXPECT_OK(registry.relinquish({handle, 0x7101U}));

    Status early_reclaim = registry.reclaim({handle, sender});
    FFA_EXPECT_ERROR(ErrorCode::ReclaimBeforeRelinquish, early_reclaim);

    FFA_EXPECT_OK(registry.relinquish({handle, 0x7102U}));
    FFA_EXPECT_OK(registry.reclaim({handle, sender}));
    FFA_EXPECT_EQ(registry.active_transaction_count(), 0U);
    FFA_EXPECT_TRUE(registry.find(handle)->reclaimed);
}

void test_lend_lifecycle_suspends_sender_access() {
    std::cout << "test_lend_lifecycle_suspends_sender_access\n";
    const uint64_t handle = 0x8001ULL;
    const uint64_t tag = 0x8002ULL;
    const std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Lend, handle, tag,
        {endpoint(0x8201U, DataAccess::ReadWrite, false, 0x90000000ULL, 2U)});

    ParseResult parsed = parse_must_succeed(bytes, TransactionKind::Lend);
    FFA_EXPECT_EQ(parsed.transaction.flags, kTransactionTypeLend);

    MemoryRegistry registry;
    SubmitOutcome submitted =
        registry.submit_bytes(bytes.data(), bytes.size(), TransactionKind::Lend);
    FFA_EXPECT_OK(submitted.status);
    FFA_EXPECT_FALSE(registry.sender_access_allowed(handle));

    // A borrower may retrieve a narrower Read-Only subset of RW grant.
    FFA_EXPECT_OK(registry.retrieve(
        {handle, tag, 0x8201U, DataAccess::ReadOnly, false}));
    FFA_EXPECT_OK(registry.relinquish({handle, 0x8201U}));
    FFA_EXPECT_OK(registry.reclaim({handle, 0x1000U}));
    FFA_EXPECT_TRUE(registry.sender_access_allowed(handle));
    FFA_EXPECT_EQ(registry.active_transaction_count(), 0U);
}

void test_donate_transfer_and_owner_reclaim() {
    std::cout << "test_donate_transfer_and_owner_reclaim\n";
    const uint64_t handle = 0x9001ULL;
    const uint64_t tag = 0x9002ULL;
    const uint16_t sender = 0x1000U;
    const uint16_t donee = 0x9301U;

    const std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Donate, handle, tag,
        {endpoint(donee, DataAccess::ReadWrite, false, 0xA0000000ULL, 1U)});
    ParseResult parsed = parse_must_succeed(bytes, TransactionKind::Donate);
    FFA_EXPECT_EQ(parsed.transaction.flags, kTransactionTypeDonate);

    MemoryRegistry registry;
    FFA_EXPECT_OK(registry.submit_bytes(bytes.data(), bytes.size(),
                                        TransactionKind::Donate).status);
    FFA_EXPECT_FALSE(registry.sender_access_allowed(handle));

    Status sender_reclaim = registry.reclaim({handle, sender});
    FFA_EXPECT_ERROR(ErrorCode::OwnershipTransferred, sender_reclaim);

    FFA_EXPECT_OK(registry.retrieve(
        {handle, tag, donee, DataAccess::ReadWrite, false}));
    Status donee_early_reclaim = registry.reclaim({handle, donee});
    FFA_EXPECT_ERROR(ErrorCode::ReclaimBeforeRelinquish, donee_early_reclaim);

    FFA_EXPECT_OK(registry.relinquish({handle, donee}));
    FFA_EXPECT_OK(registry.reclaim({handle, donee}));
    FFA_EXPECT_TRUE(registry.find(handle)->reclaimed);

    const std::vector<uint8_t> two_receivers = make_bytes(
        TransactionKind::Donate, 0x9003ULL, 0x9004ULL,
        {endpoint(0x9302U, DataAccess::ReadOnly, false, 0xA1000000ULL, 1U),
         endpoint(0x9303U, DataAccess::ReadOnly, false, 0xA2000000ULL, 1U)});
    Status bad_donate = parse_and_verify(two_receivers.data(),
                                          two_receivers.size(),
                                          TransactionKind::Donate).status;
    FFA_EXPECT_ERROR(ErrorCode::DonateRequiresSingleEndpoint, bad_donate);
}

void test_duplicate_lend_overlap_is_blocked() {
    std::cout << "test_duplicate_lend_overlap_is_blocked\n";
    MemoryRegistry registry;

    const std::vector<uint8_t> first = make_bytes(
        TransactionKind::Lend, 0xA001ULL, 0xA002ULL,
        {endpoint(0xA101U, DataAccess::ReadWrite, false, 0xB0000000ULL, 2U)});
    FFA_EXPECT_OK(registry.submit_bytes(first.data(), first.size(),
                                       TransactionKind::Lend).status);

    // The second range starts inside the second 4 KiB page of the first lend.
    const std::vector<uint8_t> overlapping_lend = make_bytes(
        TransactionKind::Lend, 0xA003ULL, 0xA004ULL,
        {endpoint(0xA102U, DataAccess::ReadWrite, false, 0xB0001000ULL, 1U)});
    SubmitOutcome duplicate = registry.submit_bytes(
        overlapping_lend.data(), overlapping_lend.size(),
        TransactionKind::Lend);
    FFA_EXPECT_ERROR(ErrorCode::OverlappingActiveMemory, duplicate.status);
    FFA_EXPECT_EQ(duplicate.handle, 0U);

    const std::vector<uint8_t> overlapping_share = make_bytes(
        TransactionKind::Share, 0xA005ULL, 0xA006ULL,
        {endpoint(0xA103U, DataAccess::ReadOnly, false, 0xB0000000ULL, 2U)});
    SubmitOutcome share_over_lend = registry.submit_bytes(
        overlapping_share.data(), overlapping_share.size(),
        TransactionKind::Share);
    FFA_EXPECT_ERROR(ErrorCode::OverlappingActiveMemory,
                     share_over_lend.status);

    // Return and reclaim the original lend; the overlapping transaction can
    // then be admitted because the physical alias is no longer active.
    FFA_EXPECT_OK(registry.retrieve(
        {0xA001ULL, 0xA002ULL, 0xA101U, DataAccess::ReadWrite, false}));
    FFA_EXPECT_OK(registry.relinquish({0xA001ULL, 0xA101U}));
    FFA_EXPECT_OK(registry.reclaim({0xA001ULL, 0x1000U}));

    SubmitOutcome retry = registry.submit_bytes(
        overlapping_lend.data(), overlapping_lend.size(),
        TransactionKind::Lend);
    FFA_EXPECT_OK(retry.status);
    FFA_EXPECT_EQ(retry.handle, 0xA003ULL);
}

void test_early_reclaim_after_retrieve_is_rejected() {
    std::cout << "test_early_reclaim_after_retrieve_is_rejected\n";
    const std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Share, 0xB001ULL, 0xB002ULL,
        {endpoint(0xB201U, DataAccess::ReadWrite, false, 0xC0000000ULL, 1U)});
    MemoryRegistry registry;
    FFA_EXPECT_OK(registry.submit_bytes(bytes.data(), bytes.size(),
                                        TransactionKind::Share).status);
    FFA_EXPECT_OK(registry.retrieve(
        {0xB001ULL, 0xB002ULL, 0xB201U, DataAccess::ReadWrite, false}));

    Status early = registry.reclaim({0xB001ULL, 0x1000U});
    FFA_EXPECT_ERROR(ErrorCode::ReclaimBeforeRelinquish, early);

    FFA_EXPECT_OK(registry.relinquish({0xB001ULL, 0xB201U}));
    FFA_EXPECT_OK(registry.reclaim({0xB001ULL, 0x1000U}));

    Status double_reclaim = registry.reclaim({0xB001ULL, 0x1000U});
    FFA_EXPECT_ERROR(ErrorCode::ReclaimStateInvalid, double_reclaim);
}

void test_descriptor_bounds_count_and_range_errors() {
    std::cout << "test_descriptor_bounds_count_and_range_errors\n";

    std::vector<uint8_t> truncated(10U, 0U);
    ParseResult truncated_result =
        parse_descriptor(truncated.data(), truncated.size());
    FFA_EXPECT_ERROR(ErrorCode::BufferTooShort, truncated_result.status);

    ParseResult null_result = parse_descriptor(nullptr, 0U);
    FFA_EXPECT_ERROR(ErrorCode::NullBuffer, null_result.status);

    std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Share, 0xC001ULL, 0xC002ULL,
        {endpoint(0xC301U, DataAccess::ReadWrite, false, 0x80000000ULL, 1U)});
    const uint32_t composite_offset =
        parse_must_succeed(bytes, TransactionKind::Share)
            .transaction.endpoints[0]
            .composite_offset;

    std::vector<uint8_t> offset_oob = bytes;
    put_u32_le(offset_oob, kHeaderOffsetEndpointOffset,
               static_cast<uint32_t>((offset_oob.size() + 100U + 15U) &
                                      ~static_cast<std::size_t>(15U)));
    FFA_EXPECT_ERROR(EndpointArrayOutOfBounds,
                     parse_descriptor(offset_oob.data(), offset_oob.size()).status);

    std::vector<uint8_t> count_huge = bytes;
    put_u32_le(count_huge, kHeaderOffsetEndpointCount, 0xFFFFFFFFU);
    FFA_EXPECT_ERROR(EndpointArrayOutOfBounds,
                     parse_descriptor(count_huge.data(), count_huge.size()).status);

    std::vector<uint8_t> misaligned = bytes;
    put_u32_le(misaligned, kHeaderOffsetEndpointOffset, 50U);
    FFA_EXPECT_ERROR(InvalidEndpointOffsetAlignment,
                     parse_descriptor(misaligned.data(), misaligned.size()).status);

    std::vector<uint8_t> composite_oob = bytes;
    put_u32_le(composite_oob,
               kHeaderWireSize + kEndpointAccessOffsetCompositeOffset,
               0xFFFFFF00U);
    FFA_EXPECT_ERROR(CompositeHeaderOutOfBounds,
                     parse_descriptor(composite_oob.data(), composite_oob.size()).status);

    std::vector<uint8_t> count_mismatch = bytes;
    put_u32_le(count_mismatch,
               composite_offset + kCompositeOffsetTotalPageCount, 99U);
    FFA_EXPECT_ERROR(PageCountMismatch,
                     parse_descriptor(count_mismatch.data(), count_mismatch.size()).status);

    std::vector<uint8_t> zero_pages = bytes;
    const std::size_t first_range_page_count_offset =
        composite_offset + kCompositeHeaderWireSize +
        kAddressRangeOffsetPageCount;
    put_u32_le(zero_pages, first_range_page_count_offset, 0U);
    FFA_EXPECT_ERROR(ZeroPageCount,
                     parse_descriptor(zero_pages.data(), zero_pages.size()).status);

    std::vector<uint8_t> wrap = bytes;
    const std::size_t first_range_base_offset =
        composite_offset + kCompositeHeaderWireSize + kAddressRangeOffsetBase;
    put_u64_le(wrap, first_range_base_offset, 0xFFFFFFFFFFFFF000ULL);
    FFA_EXPECT_ERROR(AddressWrap,
                     parse_descriptor(wrap.data(), wrap.size()).status);

    const std::vector<uint8_t> overlapping_ranges = make_bytes(
        TransactionKind::Share, 0xC003ULL, 0xC004ULL,
        {EndpointSpec{0xC302U, DataAccess::ReadWrite, false,
                      {{0x80000000ULL, 2U, 0U}, {0x80001000ULL, 1U, 0U}}}});
    FFA_EXPECT_ERROR(OverlappingRanges,
                     parse_descriptor(overlapping_ranges.data(),
                                       overlapping_ranges.size())
                         .status);

    const std::vector<uint8_t> unaligned_base = make_bytes(
        TransactionKind::Share, 0xC005ULL, 0xC006ULL,
        {endpoint(0xC303U, DataAccess::ReadOnly, false, 0x80000001ULL, 1U)});
    FFA_EXPECT_ERROR(InvalidPageAlignment,
                     parse_descriptor(unaligned_base.data(), unaligned_base.size())
                         .status);
}

void test_permission_attribute_and_type_validation() {
    std::cout << "test_permission_attribute_and_type_validation\n";
    std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Share, 0xD001ULL, 0xD002ULL,
        {endpoint(0xD401U, DataAccess::ReadWrite, false, 0x80000000ULL, 1U)});

    std::vector<uint8_t> wx = bytes;
    put_u8(wx, kHeaderWireSize + 3U, kAccessFlagsExecute);
    FFA_EXPECT_ERROR(WriteExecuteCombination,
                     parse_descriptor(wx.data(), wx.size()).status);

    std::vector<uint8_t> reserved_access_flags = bytes;
    put_u8(reserved_access_flags, kHeaderWireSize + 3U, 0x80U);
    FFA_EXPECT_ERROR(ReservedBitsSet,
                     parse_descriptor(reserved_access_flags.data(),
                                       reserved_access_flags.size())
                         .status);

    std::vector<uint8_t> reserved_attribute = bytes;
    put_u16_le(
        reserved_attribute, kHeaderOffsetAttributes,
        static_cast<uint16_t>(kNormalWriteBackInnerAttributes |
                              kMemoryAttributeReservedMask));
    FFA_EXPECT_ERROR(ReservedBitsSet,
                     parse_descriptor(reserved_attribute.data(),
                                       reserved_attribute.size())
                         .status);

    std::vector<uint8_t> bad_share_domain = bytes;
    put_u8(bad_share_domain, kHeaderOffsetAttributes, 0x01U);
    FFA_EXPECT_ERROR(InvalidMemoryAttributes,
                     parse_descriptor(bad_share_domain.data(),
                                     bad_share_domain.size())
                         .status);

    std::vector<uint8_t> type_mismatch = bytes;
    put_u8(type_mismatch, kHeaderOffsetFlags, kTransactionTypeLend);
    FFA_EXPECT_ERROR(TransactionTypeMismatch,
                     parse_and_verify(type_mismatch.data(), type_mismatch.size(),
                                      TransactionKind::Share)
                         .status);

    std::vector<uint8_t> reserved_header_flags = bytes;
    put_u8(reserved_header_flags, kHeaderOffsetFlags, 0x80U);
    FFA_EXPECT_ERROR(ReservedBitsSet,
                     parse_descriptor(reserved_header_flags.data(),
                                       reserved_header_flags.size())
                         .status);

    std::vector<uint8_t> flags_high_reserved = bytes;
    put_u32_le(flags_high_reserved, kHeaderOffsetFlags, 0x00000100U);
    FFA_EXPECT_ERROR(ReservedBitsSet,
                     parse_descriptor(flags_high_reserved.data(),
                                     flags_high_reserved.size())
                         .status);

    std::vector<uint8_t> attribute_high_byte = bytes;
    put_u16_le(attribute_high_byte, kHeaderOffsetAttributes, 0x012FU);
    FFA_EXPECT_ERROR(ReservedBitsSet,
                     parse_descriptor(attribute_high_byte.data(),
                                       attribute_high_byte.size())
                         .status);

    std::vector<uint8_t> header_reserved_36 = bytes;
    put_u32_le(header_reserved_36, kHeaderOffsetReserved36, 1U);
    FFA_EXPECT_ERROR(ReservedBitsSet,
                     parse_descriptor(header_reserved_36.data(),
                                       header_reserved_36.size())
                         .status);

    std::vector<uint8_t> header_reserved_40 = bytes;
    put_u64_le(header_reserved_40, kHeaderOffsetReserved40, 1U);
    FFA_EXPECT_ERROR(ReservedBitsSet,
                     parse_descriptor(header_reserved_40.data(),
                                     header_reserved_40.size())
                         .status);
}

void test_retrieve_identity_tag_and_permission_subset() {
    std::cout << "test_retrieve_identity_tag_and_permission_subset\n";
    const uint64_t handle = 0xE001ULL;
    const uint64_t tag = 0xE002ULL;
    const uint16_t receiver = 0xE501U;
    const std::vector<uint8_t> bytes = make_bytes(
        TransactionKind::Share, handle, tag,
        {endpoint(receiver, DataAccess::ReadOnly, false, 0xE0000000ULL, 1U)});

    MemoryRegistry registry;
    FFA_EXPECT_OK(registry.submit_bytes(bytes.data(), bytes.size(),
                                        TransactionKind::Share).status);

    FFA_EXPECT_ERROR(
        EndpointNotAuthorized,
        registry.retrieve({handle, tag, 0xEEEEU, DataAccess::ReadOnly, false}));
    FFA_EXPECT_ERROR(
        TagMismatch,
        registry.retrieve({handle, 0xDEADBEEFULL, receiver,
                           DataAccess::ReadOnly, false}));
    FFA_EXPECT_ERROR(
        PermissionSubsetViolation,
        registry.retrieve({handle, tag, receiver, DataAccess::ReadWrite, false}));
    FFA_EXPECT_ERROR(
        PermissionSubsetViolation,
        registry.retrieve({handle, tag, receiver, DataAccess::ReadOnly, true}));
    FFA_EXPECT_ERROR(
        WriteExecuteCombination,
        registry.retrieve({handle, tag, receiver, DataAccess::ReadWrite, true}));
    FFA_EXPECT_ERROR(HandleNotFound,
                     registry.retrieve({0xF000ULL, tag, receiver,
                                        DataAccess::ReadOnly, false}));

    FFA_EXPECT_OK(registry.retrieve(
        {handle, tag, receiver, DataAccess::ReadOnly, false}));
    FFA_EXPECT_OK(registry.relinquish({handle, receiver}));
    FFA_EXPECT_OK(registry.reclaim({handle, 0x1000U}));
}

}  // namespace

int main() {
    test_parse_valid_v11_fields();
    test_share_multi_endpoint_lifecycle_and_reclaim_gate();
    test_lend_lifecycle_suspends_sender_access();
    test_donate_transfer_and_owner_reclaim();
    test_duplicate_lend_overlap_is_blocked();
    test_early_reclaim_after_retrieve_is_rejected();
    test_descriptor_bounds_count_and_range_errors();
    test_permission_attribute_and_type_validation();
    test_retrieve_identity_tag_and_permission_subset();

    std::cout << "\nFF-A verifier tests: " << g_checks << " checks, "
              << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
