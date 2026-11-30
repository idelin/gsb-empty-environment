#include "test_framework.hpp"

using namespace ebpf_verify;

TEST_CASE(validate_all_accepts_coherent_multi_tenant_policy) {
    Verifier verifier;

    MapDefinition shared_hash{
        1, 1u, MapType::HASH, 4u, 64u, 32u, BPF_F_LOCK};
    MapDefinition shared_ringbuf{
        2, 2u, MapType::RINGBUF, 0u, 0u, kPageSize * 2u, 0u};
    MapDefinition tail_table{3, 1u, MapType::PROG_ARRAY, 4u, 4u, 8u, 0u};

    ValueLayout layout;
    layout.map_id = 1;
    layout.value_size = 64;
    layout.fields.push_back(
        SpecialField{SpecialKind::SPIN_LOCK, 0u, 4u});
    layout.fields.push_back(SpecialField{SpecialKind::KPTR, 8u, 8u});

    MapAccessIntent safe_access{
        10, 1, AccessType::WRITE, 16u, 16u};

    ProgramInfo caller{10, 1u, 2u};
    ProgramInfo callee{11, 1u, 1u};
    TailCallEdge edge{10, 3, 0u, 11};

    ValidationResult result = verifier.validate_all(
        {shared_hash, shared_ringbuf, tail_table}, {layout},
        {safe_access}, {caller, callee}, {edge});
    CHECK_OK(result);
}

TEST_CASE(validate_all_collects_distinct_policy_violations) {
    Verifier verifier;

    MapDefinition bad_ringbuf{
        1, 1u, MapType::RINGBUF, 0u, 0u, kPageSize + 1u, 0u};
    MapDefinition hash_map{
        2, 1u, MapType::HASH, 4u, 64u, 4u, 0u};
    MapDefinition foreign_table{
        3, 9u, MapType::PROG_ARRAY, 4u, 4u, 4u, 0u};

    ValueLayout layout;
    layout.map_id = 2;
    layout.value_size = 64;
    layout.fields.push_back(SpecialField{SpecialKind::KPTR, 0u, 8u});

    MapAccessIntent leaking_kptr{
        10, 2, AccessType::READ, 0u, 8u};

    ProgramInfo caller{10, 1u, 1u};
    ProgramInfo callee{11, 9u, 1u};
    TailCallEdge edge{10, 3, 0u, 11};

    ValidationResult result = verifier.validate_all(
        {bad_ringbuf, hash_map, foreign_table}, {layout},
        {leaking_kptr}, {caller, callee}, {edge});

    CHECK(!result.ok());
    CHECK_ERROR(result, ErrorCode::RINGBUF_NON_POWER_OF_TWO);
    CHECK_ERROR(result, ErrorCode::ACCESS_OVERLAPS_SPECIAL_FIELD);
    CHECK_ERROR(result, ErrorCode::CROSS_TENANT_TAIL_CALL);
}

TEST_CASE(duplicate_map_ids_are_rejected) {
    Verifier verifier;
    MapDefinition first{1, 1u, MapType::HASH, 4u, 8u, 4u, 0u};
    MapDefinition second{1, 1u, MapType::ARRAY, 4u, 8u, 4u, 0u};
    ValidationResult result =
        verifier.validate_all({first, second}, {}, {}, {}, {});
    CHECK_ERROR(result, ErrorCode::DUPLICATE_MAP_ID);
}
