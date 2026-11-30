#include <vector>

#include "capsule_audit/capsule_audit_engine.hpp"
#include "test_framework.hpp"
#include "test_support.hpp"
#include "test_support_builders.hpp"
#include "test_support_sg.hpp"

using namespace test_support;
using capsule_audit::audit_update_capsule;
using capsule_audit::CapsuleAuditRequest;
using capsule_audit::fmp_capsule_guid;

namespace {

constexpr PhysAddr DESC_BASE = 0x1000000ull;
constexpr PhysAddr DESC_BASE_2 = 0x1800000ull;
constexpr PhysAddr DATA_BASE = 0x2000000ull;
constexpr PhysAddr STAGING_BASE = 0x4000000ull;

CapsuleAuditRequest make_request(
    SimMemory& memory,
    const PlatformLayout& layout,
    PhysAddr root,
    std::uint64_t staging_size,
    const std::vector<Guid>& guids) {
    CapsuleAuditRequest request;
    request.memory = &memory;
    request.layout = &layout;
    request.root_sg_address = root;
    request.staging_target = PhysRange{STAGING_BASE, staging_size};
    request.allowed_guids = guids;
    return request;
}

}  // namespace

TEST_CASE(engine_full_valid_fmp_capsule_passes_pipeline) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64},
         FmpItemSpec{2, 128, 16, 2}});

    std::vector<std::size_t> splits{
        28u, 64u, 100u, built.bytes.size() - 192u};
    auto sg = place_capsule_sg(memory, built.bytes, splits,
                               DATA_BASE, DESC_BASE, DESC_BASE_2, 2);
    memory.allocate(
        STAGING_BASE,
        std::vector<std::uint8_t>(built.bytes.size(), 0u));

    auto platform = make_layout();
    auto request = make_request(
        memory, platform, sg.root_address,
        static_cast<std::uint64_t>(built.bytes.size()),
        {fmp_capsule_guid()});

    auto result = audit_update_capsule(request);

    CHECK_STATUS(result.status, AuditStatus::Ok);
    CHECK_EQ(result.walk.data_blocks.size(), 4u);
    CHECK_EQ(result.walk.continuation_count, 1u);
    CHECK_EQ(result.capsule.fmp_items.size(), 2u);
    CHECK_TRUE(result.reassembled_capsule == built.bytes);
}

TEST_CASE(engine_rejects_sg_cycle_before_capsule_parse) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(memory, DESC_BASE,
                           {{64ull, DATA_BASE}, {0ull, DESC_BASE}});
    auto platform = make_layout();
    auto request = make_request(memory, platform, DESC_BASE, 64ull,
                                {fmp_capsule_guid()});

    auto result = audit_update_capsule(request);

    CHECK_STATUS(result.status, AuditStatus::SgListCycle);
}

TEST_CASE(engine_rejects_data_block_in_smram) {
    SimMemory memory;
    memory.allocate(Platform::SMRAM_BASE,
                    std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(
        memory, DESC_BASE,
        {{64ull, Platform::SMRAM_BASE}, {0ull, 0ull}});
    auto platform = make_layout();
    auto request = make_request(memory, platform, DESC_BASE, 64ull,
                                {fmp_capsule_guid()});

    auto result = audit_update_capsule(request);

    CHECK_STATUS(result.status, AuditStatus::SmramOverlapViolation);
}

TEST_CASE(engine_rejects_size_mismatch_capsule) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}});
    built.bytes.push_back(0u);
    auto sg = place_capsule_sg(
        memory, built.bytes, {built.bytes.size()},
        DATA_BASE, DESC_BASE, DESC_BASE_2);
    memory.allocate(STAGING_BASE,
                    std::vector<std::uint8_t>(built.bytes.size(), 0u));

    auto platform = make_layout();
    auto request = make_request(
        memory, platform, sg.root_address,
        static_cast<std::uint64_t>(built.bytes.size()),
        {fmp_capsule_guid()});

    auto result = audit_update_capsule(request);

    CHECK_STATUS(result.status, AuditStatus::CapsuleSizeMismatch);
}

TEST_CASE(engine_rejects_invalid_flags) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_INITIATE_RESET,
        {FmpItemSpec{1, 64}});
    auto sg = place_capsule_sg(memory, built.bytes,
                               {built.bytes.size()},
                               DATA_BASE, DESC_BASE, DESC_BASE_2);
    memory.allocate(STAGING_BASE,
                    std::vector<std::uint8_t>(built.bytes.size(), 0u));

    auto platform = make_layout();
    auto request = make_request(
        memory, platform, sg.root_address,
        static_cast<std::uint64_t>(built.bytes.size()),
        {fmp_capsule_guid()});

    auto result = audit_update_capsule(request);

    CHECK_STATUS(result.status, AuditStatus::CapsuleFlagsInvalid);
}

TEST_CASE(engine_rejects_fmp_item_overlap) {
    SimMemory memory;
    auto built = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 200}, FmpItemSpec{2, 64}});
    const std::uint32_t first_offset =
        capsule_audit::load_le32(built.bytes.data() + 36);
    const std::uint32_t second_offset =
        capsule_audit::load_le32(built.bytes.data() + 40);
    std::vector<std::uint8_t> second_header(
        built.bytes.begin() + second_offset,
        built.bytes.begin() + second_offset + 32);
    const std::uint32_t overlapping_offset = first_offset + 64u;
    for (std::size_t byte = 0; byte < second_header.size(); ++byte) {
        built.bytes[overlapping_offset + byte] = second_header[byte];
    }
    put_le32(built.bytes.data() + 40, overlapping_offset);

    auto sg = place_capsule_sg(memory, built.bytes,
                               {built.bytes.size()},
                               DATA_BASE, DESC_BASE, DESC_BASE_2);
    memory.allocate(STAGING_BASE,
                    std::vector<std::uint8_t>(built.bytes.size(), 0u));

    auto platform = make_layout();
    auto request = make_request(
        memory, platform, sg.root_address,
        static_cast<std::uint64_t>(built.bytes.size()),
        {fmp_capsule_guid()});

    auto result = audit_update_capsule(request);

    CHECK_STATUS(result.status, AuditStatus::FmpItemsOverlap);
}

TEST_CASE(engine_rejects_invalid_arguments) {
    SimMemory memory;
    auto platform = make_layout();
    CapsuleAuditRequest request;

    auto result = audit_update_capsule(request);

    CHECK_STATUS(result.status, AuditStatus::InvalidArgument);
}
