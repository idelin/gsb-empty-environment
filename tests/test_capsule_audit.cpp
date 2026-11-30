#include <vector>

#include "capsule_audit/capsule_audit.hpp"
#include "capsule_audit/sg_walker.hpp"
#include "test_framework.hpp"
#include "test_support.hpp"
#include "test_support_builders.hpp"
#include "test_support_sg.hpp"

using namespace test_support;
using capsule_audit::audit_capsule;
using capsule_audit::fmp_capsule_guid;
using capsule_audit::walk_sg_list;

namespace {

constexpr PhysAddr DESC_BASE = 0x1000000ull;
constexpr PhysAddr DESC_BASE_2 = 0x1800000ull;
constexpr PhysAddr DATA_BASE = 0x2000000ull;

std::vector<Guid> allowed_guids() {
    Guid other = capsule_audit::make_efi_guid(
        0x12345678u, 0x1122u, 0x3344u,
        0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11);
    return {fmp_capsule_guid(), other};
}

capsule_audit::SgWalkResult place_and_walk(
    SimMemory& memory,
    const std::vector<std::uint8_t>& bytes,
    const std::vector<std::size_t>& splits,
    std::size_t continuation_after = 0) {
    auto layout = place_capsule_sg(memory, bytes, splits,
                                   DATA_BASE, DESC_BASE, DESC_BASE_2,
                                   continuation_after);
    AuditPolicy policy;
    auto walk = walk_sg_list(memory, layout.root_address, policy);
    if (walk.status != AuditStatus::Ok) {
        throw test_framework::Failure{"place_and_walk: SG walk failed"};
    }
    return walk;
}

}  // namespace

TEST_CASE(capsule_valid_multi_block_fmp_passes) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}, FmpItemSpec{2, 128, 8}});

    std::vector<std::size_t> splits{
        16u, 28u, 77u, built.bytes.size() - 121u};
    auto walk = place_and_walk(memory, built.bytes, splits, 2);
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::Ok);
    CHECK_TRUE(report.is_fmp_capsule);
    CHECK_EQ(report.fmp_items.size(), 2u);
    CHECK_EQ(report.capsule_image_size,
             static_cast<std::uint64_t>(built.bytes.size()));
    CHECK_TRUE(report.fmp_items[0].item_range.base <
               report.fmp_items[1].item_range.base);
}

TEST_CASE(capsule_valid_fmp_with_embedded_driver_passes) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}}, 1);

    auto walk = place_and_walk(memory, built.bytes,
                               {40u, built.bytes.size() - 40u}, 1);
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::Ok);
    CHECK_EQ(report.fmp_items.size(), 2u);
}

TEST_CASE(capsule_plain_guid_with_valid_flags_passes) {
    SimMemory memory;
    Guid other = allowed_guids()[1];
    auto bytes = build_plain_capsule(other, 0u, 128u);
    auto walk = place_and_walk(memory, bytes, {64u, 64u});

    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::Ok);
    CHECK_FALSE(report.is_fmp_capsule);
}

TEST_CASE(capsule_truncated_stream_is_size_mismatch) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    built.bytes.pop_back();

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleSizeMismatch);
}

TEST_CASE(capsule_extra_undeclared_byte_is_size_mismatch) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    built.bytes.push_back(0u);

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleSizeMismatch);
}

TEST_CASE(capsule_smaller_than_header_is_too_small) {
    SimMemory memory;
    std::vector<std::uint8_t> tiny(20u, 0u);
    auto walk = place_and_walk(memory, tiny, {tiny.size()});

    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleTooSmall);
}

TEST_CASE(capsule_header_size_below_minimum_is_invalid) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    put_le32(built.bytes.data() + 16, 24u);

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleHeaderInvalid);
}

TEST_CASE(capsule_header_size_above_image_size_is_invalid) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    put_le32(built.bytes.data() + 16,
             static_cast<std::uint32_t>(built.bytes.size() + 8u));

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleHeaderInvalid);
}

TEST_CASE(capsule_unauthorized_guid_is_rejected) {
    SimMemory memory;
    Guid unknown = capsule_audit::make_efi_guid(
        0xAAAAAAAAu, 0xBBBBu, 0xCCCCu,
        1, 2, 3, 4, 5, 6, 7, 8);
    auto bytes = build_plain_capsule(unknown, 0u, 128u);
    auto walk = place_and_walk(memory, bytes, {128u});

    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleGuidUnauthorized);
}

TEST_CASE(capsule_reserved_flag_bit_is_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(0x80000u,
                                   {FmpItemSpec{1, 64}});
    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});

    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleFlagsInvalid);
}

TEST_CASE(capsule_initiate_reset_without_persist_is_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_INITIATE_RESET,
        {FmpItemSpec{1, 64}});
    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});

    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleFlagsInvalid);
}

TEST_CASE(capsule_populate_table_without_persist_is_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        capsule_audit::CAPSULE_FLAGS_POPULATE_SYSTEM_TABLE,
        {FmpItemSpec{1, 64}});
    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});

    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::CapsuleFlagsInvalid);
}

TEST_CASE(capsule_all_reset_flags_together_pass) {
    SimMemory memory;
    const std::uint32_t flags =
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET |
        capsule_audit::CAPSULE_FLAGS_POPULATE_SYSTEM_TABLE |
        CAPSULE_FLAGS_INITIATE_RESET;
    auto built = build_fmp_capsule(flags, {FmpItemSpec{1, 64}});
    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});

    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::Ok);
}

TEST_CASE(fmp_version_not_one_is_invalid) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    put_le32(built.bytes.data() + 28, 2u);

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::FmpHeaderInvalid);
}

TEST_CASE(fmp_item_offset_beyond_image_size_is_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    put_le32(built.bytes.data() + 36,
             static_cast<std::uint32_t>(built.bytes.size() + 16u));

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(
        report.status, AuditStatus::FmpItemOffsetOutOfRange);
}

TEST_CASE(fmp_non_monotonic_offset_is_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}, FmpItemSpec{2, 64}});
    const std::uint32_t first_offset =
        capsule_audit::load_le32(built.bytes.data() + 36);
    put_le32(built.bytes.data() + 40, first_offset);

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(
        report.status, AuditStatus::FmpItemOffsetOutOfRange);
}

TEST_CASE(fmp_item_header_crossing_capsule_end_is_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    put_le32(built.bytes.data() + 36,
             static_cast<std::uint32_t>(built.bytes.size() - 4u));

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(
        report.status, AuditStatus::FmpItemHeaderOutOfRange);
}

TEST_CASE(fmp_item_size_crossing_capsule_end_is_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    const std::uint32_t item_offset =
        capsule_audit::load_le32(built.bytes.data() + 36);
    put_le32(built.bytes.data() + item_offset + 4,
             static_cast<std::uint32_t>(built.bytes.size()));

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(
        report.status, AuditStatus::FmpItemHeaderOutOfRange);
}

TEST_CASE(fmp_overlapping_items_are_rejected) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 200}, FmpItemSpec{2, 64}});
    const std::uint32_t first_offset =
        capsule_audit::load_le32(built.bytes.data() + 36);
    const std::uint32_t second_offset =
        capsule_audit::load_le32(built.bytes.data() + 40);
    // Move the second, fully valid image header inside the first item's
    // range while keeping every header field inside the capsule boundary.
    std::vector<std::uint8_t> second_header(
        built.bytes.begin() + second_offset,
        built.bytes.begin() + second_offset + 32);
    const std::uint32_t overlapping_offset = first_offset + 64u;
    for (std::size_t byte = 0; byte < second_header.size(); ++byte) {
        built.bytes[overlapping_offset + byte] = second_header[byte];
    }
    put_le32(built.bytes.data() + 40, overlapping_offset);

    auto walk = place_and_walk(memory, built.bytes,
                               {built.bytes.size()});
    AuditPolicy policy;
    auto report = audit_capsule(memory, walk, allowed_guids(), policy);

    CHECK_STATUS(report.status, AuditStatus::FmpItemsOverlap);
}
