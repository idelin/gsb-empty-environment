#include <vector>

#include "capsule_audit/sg_walker.hpp"
#include "test_framework.hpp"
#include "test_support.hpp"
#include "test_support_builders.hpp"
#include "test_support_sg.hpp"

using namespace test_support;
using capsule_audit::walk_sg_list;

namespace {

constexpr PhysAddr DESC_BASE = 0x1000000ull;
constexpr PhysAddr DESC_BASE_2 = 0x1800000ull;
constexpr PhysAddr DATA_BASE = 0x2000000ull;

}  // namespace

TEST_CASE(sg_single_data_block_and_terminator_is_valid) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(128u, 0xABu));
    write_descriptor_array(memory, DESC_BASE,
                           {{128ull, DATA_BASE}, {0ull, 0ull}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::Ok);
    CHECK_EQ(result.nodes.size(), 2u);
    CHECK_EQ(result.data_blocks.size(), 1u);
    CHECK_EQ(result.total_bytes, 128u);
    CHECK_EQ(result.continuation_count, 0u);
}

TEST_CASE(sg_multi_block_continuation_chain_is_valid) {
    SimMemory memory;
    auto capsule = build_fmp_capsule(
        CAPSULE_FLAGS_PERSIST_ACROSS_RESET,
        {FmpItemSpec{1, 64}, FmpItemSpec{2, 96}});

    std::vector<std::size_t> splits{32u, 48u,
                                    capsule.bytes.size() - 80u};
    auto layout = place_capsule_sg(memory, capsule.bytes, splits,
                                   DATA_BASE, DESC_BASE, DESC_BASE_2, 1);

    AuditPolicy policy;
    auto result = walk_sg_list(memory, layout.root_address, policy);

    CHECK_STATUS(result.status, AuditStatus::Ok);
    CHECK_EQ(result.data_blocks.size(), 3u);
    CHECK_EQ(result.continuation_count, 1u);
    CHECK_EQ(result.total_bytes,
             static_cast<std::uint64_t>(capsule.bytes.size()));

    capsule_audit::GatheredStream stream(memory, result.data_blocks,
                                         result.total_bytes);
    std::vector<std::uint8_t> reassembled;
    CHECK_TRUE(stream.reassemble(reassembled));
    CHECK_TRUE(reassembled == capsule.bytes);
}

TEST_CASE(sg_continuation_pointing_to_visited_descriptor_is_cycle) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(64u, 1u));
    write_descriptor_array(memory, DESC_BASE,
                           {{64ull, DATA_BASE}, {0ull, DESC_BASE}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgListCycle);
}

TEST_CASE(sg_continuation_into_middle_of_visited_array_is_cycle) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(64u, 1u));
    write_descriptor_array(
        memory, DESC_BASE,
        {{64ull, DATA_BASE},
         {0ull, DESC_BASE + capsule_audit::SG_DESCRIPTOR_SIZE}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgListCycle);
}

TEST_CASE(sg_overlapping_descriptor_arrays_are_rejected) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(64u, 1u));
    write_descriptor_array(
        memory, DESC_BASE,
        {{32ull, DATA_BASE},
         {0ull, DESC_BASE + capsule_audit::SG_DESCRIPTOR_SIZE}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgListCycle);
}

TEST_CASE(sg_overlapping_data_blocks_are_rejected) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(256u, 1u));
    write_descriptor_array(
        memory, DESC_BASE,
        {{128ull, DATA_BASE},
         {128ull, DATA_BASE + 64ull},
         {0ull, 0ull}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgDataBlockOverlap);
}

TEST_CASE(sg_data_block_aliasing_descriptor_node_is_rejected) {
    SimMemory memory;
    write_descriptor_array(
        memory, DESC_BASE,
        {{capsule_audit::SG_DESCRIPTOR_SIZE, DESC_BASE}, {0ull, 0ull}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgDescriptorDataOverlap);
}

TEST_CASE(sg_data_block_length_wrap_is_rejected) {
    SimMemory memory;
    write_descriptor_array(
        memory, DESC_BASE,
        {{0xFFFFFFFFFFFFFFFFull, 0x1000ull}, {0ull, 0ull}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgAddressWrap);
}

TEST_CASE(sg_unbacked_data_block_is_rejected) {
    SimMemory memory;
    write_descriptor_array(memory, DESC_BASE,
                           {{64ull, 0x3000000ull}, {0ull, 0ull}});

    AuditPolicy policy;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::MemoryNotBacked);
}

TEST_CASE(sg_unbacked_descriptor_node_is_rejected) {
    SimMemory memory;
    AuditPolicy policy;
    auto result = walk_sg_list(memory, 0x3000000ull, policy);

    CHECK_STATUS(result.status, AuditStatus::MemoryNotBacked);
}

TEST_CASE(sg_descriptor_count_limit_is_enforced) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(256u, 1u));
    std::vector<std::pair<std::uint64_t, std::uint64_t>> entries;
    for (std::uint32_t index = 0; index < 8u; ++index) {
        entries.emplace_back(16ull, DATA_BASE + (index * 64ull));
    }
    entries.emplace_back(0ull, 0ull);
    write_descriptor_array(memory, DESC_BASE, entries);

    AuditPolicy policy;
    policy.max_descriptors = 4u;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgTooManyDescriptors);
}

TEST_CASE(sg_continuation_limit_is_enforced) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(256u, 1u));

    constexpr PhysAddr array_a = 0x1000000ull;
    constexpr PhysAddr array_b = 0x1100000ull;
    constexpr PhysAddr array_c = 0x1200000ull;
    write_descriptor_array(memory, array_a,
                           {{16ull, DATA_BASE}, {0ull, array_b}});
    write_descriptor_array(memory, array_b,
                           {{16ull, DATA_BASE + 64ull},
                            {0ull, array_c}});
    write_descriptor_array(memory, array_c,
                           {{16ull, DATA_BASE + 128ull}, {0ull, 0ull}});

    AuditPolicy policy;
    policy.max_continuations = 1u;
    auto result = walk_sg_list(memory, array_a, policy);

    CHECK_STATUS(result.status, AuditStatus::SgTooManyContinuations);
}

TEST_CASE(sg_total_byte_limit_is_enforced) {
    SimMemory memory;
    memory.allocate(DATA_BASE, std::vector<std::uint8_t>(256u, 1u));
    write_descriptor_array(memory, DESC_BASE,
                           {{256ull, DATA_BASE}, {0ull, 0ull}});

    AuditPolicy policy;
    policy.max_total_sg_bytes = 128ull;
    auto result = walk_sg_list(memory, DESC_BASE, policy);

    CHECK_STATUS(result.status, AuditStatus::SgTotalSizeOverflow);
}
