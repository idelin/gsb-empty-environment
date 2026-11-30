#include "test_framework.hpp"

#include <limits>

using namespace ebpf_verify;

namespace {

MapDefinition make_map(MapType type, std::uint32_t id,
                       std::uint32_t key_size, std::uint32_t value_size,
                       std::uint32_t max_entries,
                       std::uint32_t flags = 0u) {
    return MapDefinition{id, /*owner_tenant=*/7u, type, key_size, value_size,
                         max_entries, flags};
}

}  // namespace

TEST_CASE(valid_hash_array_prog_array_and_ringbuf) {
    Verifier verifier;
    CHECK_OK(verifier.validate_map(
        make_map(MapType::HASH, 1, 8, 32, 1024)));
    CHECK_OK(verifier.validate_map(
        make_map(MapType::ARRAY, 2, 4, 16, 64)));
    CHECK_OK(verifier.validate_map(
        make_map(MapType::PROG_ARRAY, 3, 4, 4, 16)));
    CHECK_OK(verifier.validate_map(
        make_map(MapType::RINGBUF, 4, 0, 0, kPageSize)));
    CHECK_OK(verifier.validate_map(
        make_map(MapType::RINGBUF, 5, 0, 0, kPageSize * 64u)));
}

TEST_CASE(valid_percpu_hash_within_quota) {
    ValidationConfig config;
    config.num_possible_cpus = 4u;
    Verifier verifier(config);
    CHECK_OK(verifier.validate_map(
        make_map(MapType::PERCPU_HASH, 10, 4, 32, 128)));
    CHECK_OK(verifier.validate_map(
        make_map(MapType::PERCPU_ARRAY, 11, 4, 8, 16)));
}

TEST_CASE(ringbuf_rejects_non_power_of_two) {
    Verifier verifier;
    ValidationResult result = verifier.validate_map(
        make_map(MapType::RINGBUF, 20, 0, 0, kPageSize + 8u));
    CHECK_ERROR(result, ErrorCode::RINGBUF_NON_POWER_OF_TWO);
    CHECK_ERROR(result, ErrorCode::RINGBUF_NOT_PAGE_ALIGNED);
}

TEST_CASE(ringbuf_rejects_power_of_two_smaller_than_page) {
    Verifier verifier;
    ValidationResult result = verifier.validate_map(
        make_map(MapType::RINGBUF, 21, 0, 0, 1024u));
    CHECK_ERROR(result, ErrorCode::RINGBUF_NOT_PAGE_ALIGNED);
    CHECK(!result.contains(ErrorCode::RINGBUF_NON_POWER_OF_TWO));
}

TEST_CASE(ringbuf_rejects_nonzero_key_or_value_size) {
    Verifier verifier;
    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::RINGBUF, 22, 4, 0, kPageSize)),
        ErrorCode::RINGBUF_INVALID_SIZES);
    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::RINGBUF, 23, 0, 4, kPageSize)),
        ErrorCode::RINGBUF_INVALID_SIZES);
}

TEST_CASE(array_and_prog_array_require_four_byte_key) {
    Verifier verifier;
    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::ARRAY, 30, 8, 16, 4)),
        ErrorCode::INVALID_KEY_SIZE);
    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::PROG_ARRAY, 31, 8, 4, 4)),
        ErrorCode::INVALID_KEY_SIZE);
    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::PROG_ARRAY, 32, 4, 8, 4)),
        ErrorCode::INVALID_VALUE_SIZE);
}

TEST_CASE(percpu_u64_multiplication_overflow_is_blocked) {
    ValidationConfig config;
    config.num_possible_cpus =
        std::numeric_limits<std::uint32_t>::max();
    Verifier verifier(config);

    const auto overflowing =
        make_map(MapType::PERCPU_HASH, 40, 4,
                 std::numeric_limits<std::uint32_t>::max(),
                 std::numeric_limits<std::uint32_t>::max());
    ValidationResult result = verifier.validate_map(overflowing);
    CHECK_ERROR(result, ErrorCode::MULTIPLY_OVERFLOW);
}

TEST_CASE(percpu_single_value_and_total_quota_are_enforced) {
    ValidationConfig config;
    config.num_possible_cpus = 8u;
    config.percpu_value_quota = 100u;
    config.total_memory_quota = 1000u;
    Verifier verifier(config);

    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::PERCPU_ARRAY, 41, 4, 16, 2)),
        ErrorCode::MEMORY_QUOTA_EXCEEDED);

    ValidationConfig total_only;
    total_only.num_possible_cpus = 4u;
    total_only.total_memory_quota = 100u;
    Verifier strict_total(total_only);
    CHECK_ERROR(
        strict_total.validate_map(
            make_map(MapType::PERCPU_ARRAY, 42, 4, 16, 16)),
        ErrorCode::MEMORY_QUOTA_EXCEEDED);
}

TEST_CASE(reserved_and_forbidden_flags_are_rejected) {
    Verifier verifier;
    constexpr std::uint32_t reserved_bit = 1u << 30;
    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::HASH, 50, 4, 16, 4, reserved_bit)),
        ErrorCode::RESERVED_FLAG_SET);

    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::ARRAY, 51, 4, 16, 4,
                     BPF_F_NO_PREALLOC)),
        ErrorCode::FORBIDDEN_FLAG_FOR_TYPE);

    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::HASH, 52, 4, 16, 4,
                     BPF_F_RDONLY_PROG | BPF_F_WRONLY_PROG)),
        ErrorCode::MUTUALLY_EXCLUSIVE_FLAGS);
}

TEST_CASE(readonly_program_flag_blocks_program_writes) {
    Verifier verifier;
    const auto readonly =
        make_map(MapType::HASH, 60, 4, 16, 4, BPF_F_RDONLY_PROG);
    CHECK_OK(verifier.validate_map(readonly, false));
    CHECK_ERROR(verifier.validate_map(readonly, true),
               ErrorCode::READONLY_MAP_WRITE);
}

TEST_CASE(zero_max_entries_is_rejected) {
    Verifier verifier;
    CHECK_ERROR(
        verifier.validate_map(
            make_map(MapType::HASH, 70, 4, 16, 0)),
        ErrorCode::ZERO_MAX_ENTRIES);
}
