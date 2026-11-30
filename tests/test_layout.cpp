#include "test_framework.hpp"

using namespace ebpf_verify;

namespace {

MapDefinition make_hash_map(std::uint32_t id,
                            MapType type = MapType::HASH,
                            std::uint32_t value_size = 128u) {
    return MapDefinition{id, 1u, type, 4u, value_size, 8u, 0u};
}

ValueLayout make_layout(
    std::uint32_t map_id, std::uint32_t value_size,
    std::initializer_list<SpecialField> fields) {
    ValueLayout layout;
    layout.map_id = map_id;
    layout.value_size = value_size;
    layout.fields.assign(fields.begin(), fields.end());
    return layout;
}

SpecialField spin_lock(std::uint32_t offset) {
    return SpecialField{SpecialKind::SPIN_LOCK, offset, 4u};
}

SpecialField timer(std::uint32_t offset) {
    return SpecialField{SpecialKind::TIMER, offset, 104u};
}

SpecialField kptr(std::uint32_t offset) {
    return SpecialField{SpecialKind::KPTR, offset, 8u};
}

}  // namespace

TEST_CASE(valid_special_field_layout_passes) {
    Verifier verifier;
    MapDefinition map = make_hash_map(1);
    ValueLayout layout = make_layout(
        1, 128, {spin_lock(0), kptr(8), timer(16)});
    CHECK_OK(verifier.validate_layout(map, layout));
}

TEST_CASE(special_field_out_of_bounds_is_rejected) {
    Verifier verifier;
    MapDefinition map = make_hash_map(2, MapType::HASH, 64u);

    ValueLayout timer_overflow = make_layout(2, 64, {timer(0)});
    timer_overflow.fields[0].offset = 32u;
    CHECK_ERROR(verifier.validate_layout(map, timer_overflow),
               ErrorCode::SPECIAL_FIELD_OUT_OF_BOUNDS);

    ValueLayout kptr_overflow = make_layout(2, 64, {kptr(60)});
    CHECK_ERROR(verifier.validate_layout(map, kptr_overflow),
                ErrorCode::SPECIAL_FIELD_OUT_OF_BOUNDS);
}

TEST_CASE(special_field_alignment_is_enforced) {
    Verifier verifier;
    MapDefinition map = make_hash_map(3);

    CHECK_ERROR(
        verifier.validate_layout(
            map, make_layout(3, 128, {spin_lock(2)})),
        ErrorCode::SPECIAL_FIELD_MISALIGNED);
    CHECK_ERROR(
        verifier.validate_layout(
            map, make_layout(3, 128, {timer(4)})),
        ErrorCode::SPECIAL_FIELD_MISALIGNED);
    CHECK_ERROR(
        verifier.validate_layout(
            map, make_layout(3, 128, {kptr(4)})),
        ErrorCode::SPECIAL_FIELD_MISALIGNED);
}

TEST_CASE(overlapping_special_fields_are_rejected) {
    Verifier verifier;
    MapDefinition map = make_hash_map(4);
    ValueLayout layout = make_layout(4, 128, {spin_lock(0), kptr(0)});
    CHECK_ERROR(verifier.validate_layout(map, layout),
               ErrorCode::SPECIAL_FIELDS_OVERLAP);
}

TEST_CASE(spin_lock_and_timer_are_forbidden_in_special_maps) {
    Verifier verifier;

    MapDefinition percpu = make_hash_map(5, MapType::PERCPU_HASH);
    CHECK_ERROR(
        verifier.validate_layout(
            percpu, make_layout(5, 128, {spin_lock(0)})),
        ErrorCode::SPECIAL_FIELD_FORBIDDEN_IN_MAP);

    MapDefinition ringbuf{6, 1u, MapType::RINGBUF, 0u, 0u,
                          kPageSize, 0u};
    CHECK_ERROR(
        verifier.validate_layout(
            ringbuf, make_layout(6, 128, {timer(0)})),
        ErrorCode::SPECIAL_FIELD_FORBIDDEN_IN_MAP);

    MapDefinition prog_array{7, 1u, MapType::PROG_ARRAY, 4u, 4u, 8u, 0u};
    CHECK_ERROR(
        verifier.validate_layout(
            prog_array, make_layout(7, 4, {spin_lock(0)})),
        ErrorCode::SPECIAL_FIELD_FORBIDDEN_IN_MAP);
}

TEST_CASE(kptr_is_allowed_in_percpu_map) {
    Verifier verifier;
    MapDefinition percpu = make_hash_map(8, MapType::PERCPU_HASH);
    CHECK_OK(verifier.validate_layout(
        percpu, make_layout(8, 128, {kptr(0)})));
}

TEST_CASE(valid_plain_access_passes) {
    Verifier verifier;
    MapDefinition map = make_hash_map(10);
    ValueLayout layout = make_layout(10, 128, {kptr(0)});
    MapAccessIntent read{100, 10, AccessType::READ, 8, 8};
    MapAccessIntent write{101, 10, AccessType::WRITE, 16, 16};
    CHECK_OK(verifier.validate_access(map, layout, read));
    CHECK_OK(verifier.validate_access(map, layout, write));
}

TEST_CASE(access_out_of_bounds_is_blocked) {
    Verifier verifier;
    MapDefinition map = make_hash_map(11, MapType::HASH, 64u);
    ValueLayout layout = make_layout(11, 64, {});
    MapAccessIntent overflow{102, 11, AccessType::WRITE, 60, 8};
    CHECK_ERROR(verifier.validate_access(map, layout, overflow),
               ErrorCode::ACCESS_OUT_OF_BOUNDS);
}

TEST_CASE(access_overlapping_timer_and_kptr_is_blocked) {
    Verifier verifier;
    MapDefinition map = make_hash_map(12);
    ValueLayout layout =
        make_layout(12, 128, {kptr(0), timer(16)});

    MapAccessIntent read_kptr{103, 12, AccessType::READ, 4, 8};
    CHECK_ERROR(verifier.validate_access(map, layout, read_kptr),
               ErrorCode::ACCESS_OVERLAPS_SPECIAL_FIELD);

    MapAccessIntent write_timer{104, 12, AccessType::WRITE, 20, 8};
    CHECK_ERROR(verifier.validate_access(map, layout, write_timer),
               ErrorCode::ACCESS_OVERLAPS_SPECIAL_FIELD);
}

TEST_CASE(partial_overlap_and_zero_size_access_are_blocked) {
    Verifier verifier;
    MapDefinition map = make_hash_map(13);
    ValueLayout layout = make_layout(13, 128, {kptr(8)});

    MapAccessIntent partial{105, 13, AccessType::WRITE, 4, 8};
    CHECK_ERROR(verifier.validate_access(map, layout, partial),
               ErrorCode::ACCESS_OVERLAPS_SPECIAL_FIELD);

    MapAccessIntent zero{106, 13, AccessType::READ, 0, 0};
    CHECK_ERROR(verifier.validate_access(map, layout, zero),
               ErrorCode::ACCESS_ZERO_SIZE);
}

TEST_CASE(readonly_map_rejects_write_access) {
    Verifier verifier;
    MapDefinition map = make_hash_map(14);
    map.map_flags = BPF_F_RDONLY_PROG;
    ValueLayout layout = make_layout(14, 128, {});
    MapAccessIntent write{107, 14, AccessType::WRITE, 0, 4};
    CHECK_ERROR(verifier.validate_access(map, layout, write),
               ErrorCode::READONLY_MAP_WRITE);
}
