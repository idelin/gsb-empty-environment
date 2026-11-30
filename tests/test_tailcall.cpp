#include "test_framework.hpp"

using namespace ebpf_verify;

namespace {

MapDefinition prog_array(std::uint32_t id, std::uint32_t tenant,
                         std::uint32_t max_entries = 16u) {
    return MapDefinition{id, tenant, MapType::PROG_ARRAY, 4u, 4u,
                         max_entries, 0u};
}

ProgramInfo program(std::uint32_t id, std::uint32_t tenant,
                    std::uint32_t privilege = 0u) {
    return ProgramInfo{id, tenant, privilege};
}

std::vector<ProgramInfo> linear_programs(std::uint32_t count) {
    std::vector<ProgramInfo> result;
    result.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        result.push_back(program(i, 1u, 0u));
    }
    return result;
}

std::vector<TailCallEdge> linear_edges(std::uint32_t edge_count,
                                       std::uint32_t map_id) {
    std::vector<TailCallEdge> result;
    result.reserve(edge_count);
    for (std::uint32_t i = 0; i < edge_count; ++i) {
        result.push_back(TailCallEdge{i, map_id, i, i + 1u});
    }
    return result;
}

}  // namespace

TEST_CASE(valid_same_tenant_tail_calls_pass) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{prog_array(1, 1u)};
    const auto programs = linear_programs(5);
    const auto edges = linear_edges(4, 1);
    CHECK_OK(verifier.validate_tail_calls(maps, programs, edges));
}

TEST_CASE(cross_tenant_tail_call_is_blocked) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{prog_array(1, 1u)};
    const auto programs =
        std::vector<ProgramInfo>{program(10, 1u), program(11, 2u)};
    const auto edges =
        std::vector<TailCallEdge>{TailCallEdge{10, 1, 0, 11}};
    CHECK_ERROR(
        verifier.validate_tail_calls(maps, programs, edges),
        ErrorCode::CROSS_TENANT_TAIL_CALL);
}

TEST_CASE(tail_call_through_foreign_tenant_map_is_blocked) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{prog_array(1, 9u)};
    const auto programs =
        std::vector<ProgramInfo>{program(10, 1u), program(11, 1u)};
    const auto edges =
        std::vector<TailCallEdge>{TailCallEdge{10, 1, 0, 11}};
    CHECK_ERROR(
        verifier.validate_tail_calls(maps, programs, edges),
        ErrorCode::CROSS_TENANT_TAIL_CALL);
}

TEST_CASE(privilege_escalation_tail_call_is_blocked) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{prog_array(1, 1u)};
    const auto programs = std::vector<ProgramInfo>{
        program(10, 1u, 1u), program(11, 1u, 5u)};
    const auto edges =
        std::vector<TailCallEdge>{TailCallEdge{10, 1, 0, 11}};
    CHECK_ERROR(
        verifier.validate_tail_calls(maps, programs, edges),
        ErrorCode::PRIVILEGE_ESCALATION);
}

TEST_CASE(index_out_of_bounds_and_non_prog_array_are_rejected) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{
        prog_array(1, 1u, 2u),
        MapDefinition{2, 1u, MapType::HASH, 4u, 8u, 4u, 0u}};
    const auto programs =
        std::vector<ProgramInfo>{program(10, 1u), program(11, 1u)};

    std::vector<TailCallEdge> oob{
        TailCallEdge{10, 1, 2u, 11}};
    CHECK_ERROR(
        verifier.validate_tail_calls(maps, programs, oob),
        ErrorCode::TAIL_CALL_INDEX_OUT_OF_BOUNDS);

    std::vector<TailCallEdge> wrong_type{
        TailCallEdge{10, 2, 0u, 11}};
    CHECK_ERROR(
        verifier.validate_tail_calls(maps, programs, wrong_type),
        ErrorCode::TAIL_CALL_TARGET_NOT_PROG_ARRAY);
}

TEST_CASE(cross_map_recursion_cycle_is_detected) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{prog_array(1, 1u),
                                                 prog_array(2, 1u)};
    const auto programs =
        std::vector<ProgramInfo>{program(10, 1u), program(11, 1u)};
    const auto edges = std::vector<TailCallEdge>{
        TailCallEdge{10, 1, 0, 11}, TailCallEdge{11, 2, 0, 10}};
    CHECK_ERROR(
        verifier.validate_tail_calls(maps, programs, edges),
        ErrorCode::TAIL_CALL_RECURSION_CYCLE);
}

TEST_CASE(exactly_33_tail_calls_pass_but_34_fail) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{prog_array(1, 1u, 64u)};

    const auto programs_at_limit = linear_programs(34);
    const auto edges_at_limit = linear_edges(33, 1);
    CHECK_OK(verifier.validate_tail_calls(maps, programs_at_limit,
                                          edges_at_limit));

    auto programs_over_limit = linear_programs(35);
    auto edges_over_limit = linear_edges(34, 1);
    CHECK_ERROR(
        verifier.validate_tail_calls(maps, programs_over_limit,
                                     edges_over_limit),
        ErrorCode::TAIL_CALL_DEPTH_EXCEEDED);
}

TEST_CASE(unknown_programs_and_maps_are_reported) {
    Verifier verifier;
    const auto maps = std::vector<MapDefinition>{prog_array(1, 1u)};
    const auto programs = std::vector<ProgramInfo>{program(10, 1u)};
    const auto edges =
        std::vector<TailCallEdge>{TailCallEdge{10, 1, 0, 99}};
    const auto result =
        verifier.validate_tail_calls(maps, programs, edges);
    CHECK_ERROR(result, ErrorCode::UNKNOWN_PROGRAM_ID);
}
