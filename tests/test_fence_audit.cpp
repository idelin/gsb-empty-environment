#include <vector>

#include "capsule_audit/fence_audit.hpp"
#include "capsule_audit/sg_walker.hpp"
#include "test_framework.hpp"
#include "test_support.hpp"
#include "test_support_builders.hpp"
#include "test_support_sg.hpp"

using namespace test_support;
using capsule_audit::audit_fences;
using capsule_audit::range_fully_in_dram;
using capsule_audit::walk_sg_list;

namespace {

constexpr PhysAddr DESC_BASE = 0x1000000ull;
constexpr PhysAddr DESC_BASE_2 = 0x1800000ull;
constexpr PhysAddr DATA_BASE = 0x2000000ull;
constexpr PhysAddr STAGING_BASE = 0x4000000ull;

capsule_audit::SgWalkResult walk_valid(SimMemory& memory,
                                       PhysAddr root,
                                       AuditPolicy policy = {}) {
    auto result = walk_sg_list(memory, root, policy);
    if (result.status != AuditStatus::Ok) {
        throw test_framework::Failure{"walk_valid: SG walk did not pass"};
    }
    return result;
}

}  // namespace

TEST_CASE(fence_valid_dram_chain_and_staging_pass) {
    SimMemory memory;
    auto capsule = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}, FmpItemSpec{2, 64}});
    auto layout = place_capsule_sg(
        memory, capsule.bytes, {64u, capsule.bytes.size() - 64u},
        DATA_BASE, DESC_BASE, DESC_BASE_2, 1);
    memory.allocate(STAGING_BASE,
                    std::vector<std::uint8_t>(capsule.bytes.size(), 0u));

    auto walk = walk_valid(memory, layout.root_address);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk,
        PhysRange{STAGING_BASE,
                  static_cast<std::uint64_t>(capsule.bytes.size())});

    CHECK_STATUS(result.status, AuditStatus::Ok);
}

TEST_CASE(fence_data_block_in_smram_is_rejected) {
    SimMemory memory;
    memory.allocate(Platform::SMRAM_BASE,
                    std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(
        memory, DESC_BASE,
        {{64ull, Platform::SMRAM_BASE}, {0ull, 0ull}});

    auto walk = walk_valid(memory, DESC_BASE);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk, PhysRange{STAGING_BASE, 64ull});

    CHECK_STATUS(result.status, AuditStatus::SmramOverlapViolation);
}

TEST_CASE(fence_data_block_one_byte_into_tseg_is_rejected) {
    SimMemory memory;
    const PhysAddr edge = Platform::SMRAM_BASE - 32ull;
    memory.allocate(edge, std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(memory, DESC_BASE,
                           {{64ull, edge}, {0ull, 0ull}});

    auto walk = walk_valid(memory, DESC_BASE);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk, PhysRange{STAGING_BASE, 64ull});

    CHECK_STATUS(result.status, AuditStatus::SmramOverlapViolation);
}

TEST_CASE(fence_data_block_in_mmio_is_rejected) {
    SimMemory memory;
    memory.allocate(Platform::MMIO_BASE,
                    std::vector<std::uint8_t>(128u, 0u));
    write_descriptor_array(
        memory, DESC_BASE,
        {{128ull, Platform::MMIO_BASE}, {0ull, 0ull}});

    auto walk = walk_valid(memory, DESC_BASE);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk, PhysRange{STAGING_BASE, 64ull});

    CHECK_STATUS(result.status, AuditStatus::MmioOverlapViolation);
}

TEST_CASE(fence_descriptor_node_in_mmio_is_rejected) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(
        memory, Platform::MMIO_BASE,
        {{64ull, DATA_BASE}, {0ull, 0ull}});

    // Descriptor bytes are physically present (e.g. an MMIO read window), but
    // the layout contract must still reject locating a node there.
    auto walk = walk_valid(memory, Platform::MMIO_BASE);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk, PhysRange{STAGING_BASE, 64ull});

    CHECK_STATUS(result.status, AuditStatus::MmioOverlapViolation);
}

TEST_CASE(fence_acpi_nvs_data_block_is_rejected) {
    SimMemory memory;
    memory.allocate(Platform::NVS_BASE,
                    std::vector<std::uint8_t>(32u, 0u));
    write_descriptor_array(
        memory, DESC_BASE,
        {{32ull, Platform::NVS_BASE}, {0ull, 0ull}});

    auto walk = walk_valid(memory, DESC_BASE);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk, PhysRange{STAGING_BASE, 64ull});

    CHECK_STATUS(result.status, AuditStatus::AcpiNvsOverlapViolation);
}

TEST_CASE(fence_staging_target_in_smram_is_rejected) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(memory, DESC_BASE,
                           {{64ull, DATA_BASE}, {0ull, 0ull}});

    auto walk = walk_valid(memory, DESC_BASE);
    auto platform = make_layout();
    memory.allocate(Platform::SMRAM_BASE,
                    std::vector<std::uint8_t>(64u, 0u));
    auto result = audit_fences(
        platform, memory, walk,
        PhysRange{Platform::SMRAM_BASE, 64ull});

    CHECK_STATUS(result.status, AuditStatus::SmramOverlapViolation);
}

TEST_CASE(fence_unbacked_staging_target_is_rejected) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(memory, DESC_BASE,
                           {{64ull, DATA_BASE}, {0ull, 0ull}});

    auto walk = walk_valid(memory, DESC_BASE);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk, PhysRange{0x5000000ull, 64ull});

    CHECK_STATUS(result.status, AuditStatus::MemoryNotBacked);
}

TEST_CASE(fence_range_outside_declared_dram_is_rejected) {
    SimMemory memory;
    const PhysAddr orphan = 0x90000000ull;
    memory.allocate(orphan, std::vector<std::uint8_t>(64u, 0u));
    write_descriptor_array(memory, DESC_BASE,
                           {{64ull, orphan}, {0ull, 0ull}});

    auto walk = walk_valid(memory, DESC_BASE);
    auto platform = make_layout();
    auto result = audit_fences(
        platform, memory, walk, PhysRange{STAGING_BASE, 64ull});

    CHECK_STATUS(result.status, AuditStatus::OutsideDram);
}

TEST_CASE(fence_dram_coverage_helper_handles_gaps) {
    auto platform = make_layout();
    CHECK_TRUE(range_fully_in_dram(platform, Platform::DRAM_BASE, 1024ull));
    CHECK_FALSE(range_fully_in_dram(
        platform, Platform::DRAM_END - 512ull, 1024ull));
    CHECK_FALSE(range_fully_in_dram(
        platform, Platform::MMIO_BASE, 16ull));
}
