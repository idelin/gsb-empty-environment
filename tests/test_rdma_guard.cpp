// Unit test suite for rdma_guard. Minimal self-contained harness (C++17 only).

#include "rdma_guard/rdma_guard.hpp"

#include <cstdint>
#include <cstdio>

using namespace rdma_guard;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                          \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(condition)) {                                                       \
            ++g_failures;                                                         \
            std::fprintf(stderr, "  [CHECK FAILED] %s:%d: %s\n", __FILE__,        \
                         __LINE__, #condition);                                   \
        }                                                                         \
    } while (0)

#define CHECK_EQ(actual, expected)                                                \
    do {                                                                          \
        auto check_actual = (actual);                                             \
        auto check_expected = (expected);                                         \
        ++g_checks;                                                               \
        if (!(check_actual == check_expected)) {                                  \
            ++g_failures;                                                         \
            std::fprintf(stderr, "  [CHECK_EQ FAILED] %s:%d: %s != %s\n",         \
                         __FILE__, __LINE__, #actual, #expected);                 \
        }                                                                         \
    } while (0)

#define CHECK_STATUS(expression, expected_status)                                 \
    do {                                                                          \
        Status check_status_value = (expression);                                 \
        ++g_checks;                                                               \
        if (check_status_value != (expected_status)) {                            \
            ++g_failures;                                                         \
            std::fprintf(stderr,                                                  \
                         "  [STATUS FAILED] %s:%d: %s -> %s (%d), expected %s "   \
                         "(%d)\n",                                                \
                         __FILE__, __LINE__, #expression,                         \
                         status_message(check_status_value),                       \
                         static_cast<int>(check_status_value),                     \
                         status_message(expected_status),                          \
                         static_cast<int>(expected_status));                       \
        }                                                                         \
    } while (0)

constexpr Access kFullMrAccess =
    Access::LocalWrite | Access::RemoteRead | Access::RemoteWrite |
    Access::RemoteAtomic | Access::MwBind;

constexpr Access kRemoteMutationAccess =
    Access::RemoteRead | Access::RemoteWrite | Access::RemoteAtomic;

MrInfo expect_register_ok(AccessController& guard, uint32_t pd_number,
                          uint64_t base, uint64_t length, Access access) {
    Result<MrInfo> result = guard.register_memory_region(
        MrRegistration{pd_number, base, length, access});
    CHECK(result.ok());
    if (!result.ok()) return MrInfo{};
    return result.value();
}

uint32_t expect_pd(AccessController& guard) {
    Result<uint32_t> pd = guard.create_protection_domain();
    CHECK(pd.ok());
    return pd.ok() ? pd.value() : 0;
}

uint32_t expect_qp(AccessController& guard, uint32_t pd_number) {
    Result<uint32_t> qp = guard.create_queue_pair(pd_number);
    CHECK(qp.ok());
    return qp.ok() ? qp.value() : 0;
}

// ---------------------------------------------------------------------------
// 1. Key codec: high 24-bit index / low 8-bit tag separation
// ---------------------------------------------------------------------------

void test_key_codec_layout() {
    CHECK_EQ(encode_memory_key(0xABCDEFu, 0x12), 0xABCDEF12u);
    CHECK_EQ(key_slot_index(0xABCDEF12u), 0xABCDEFu);
    CHECK_EQ(key_tag_value(0xABCDEF12u), static_cast<uint8_t>(0x12));
    CHECK_EQ(key_slot_index(0xFFFFFFFFu), 0xFFFFFFu);
    CHECK_EQ(key_tag_value(0xFFFFFFFFu), static_cast<uint8_t>(0xFF));

    const uint32_t key_tag_one = encode_memory_key(42, 1);
    const uint32_t key_tag_max = encode_memory_key(42, 255);
    CHECK_EQ(key_slot_index(key_tag_one), key_slot_index(key_tag_max));
    CHECK_EQ(key_tag_value(key_tag_one), static_cast<uint8_t>(1));
    CHECK_EQ(key_tag_value(key_tag_max), static_cast<uint8_t>(255));
}

// ---------------------------------------------------------------------------
// 2. Normal MR registration + remote read/write/atomic and local SGE allow
// ---------------------------------------------------------------------------

void test_mr_register_and_operations_allowed() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);

    constexpr uint64_t kBase = 0x100000;
    constexpr uint64_t kLength = 0x10000;
    const MrInfo mr = expect_register_ok(guard, pd, kBase, kLength,
                                         kFullMrAccess);
    CHECK(mr.key != 0);
    CHECK_EQ(mr.state, MrState::Registered);

    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, kBase + 0x100, 64},
                     RemoteOperation::Read),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, kBase + kLength - 16, 16},
                     RemoteOperation::Write),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, kBase + 0x1000, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, kBase + 0x1008, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::Ok);

    // Local SGE used as a send source (local read): always allowed.
    CHECK_STATUS(guard.validate_local_sge(
                     qp, Sge{mr.key, kBase + 0x200, 128}, SgeUsage::LocalRead),
                 Status::Ok);
    // Local SGE used as a receive/DMA-write buffer: needs LOCAL_WRITE.
    CHECK_STATUS(guard.validate_local_sge(
                     qp, Sge{mr.key, kBase + 0x300, 256}, SgeUsage::LocalWrite),
                 Status::Ok);

    const Statistics stats = guard.statistics();
    CHECK_EQ(stats.protection_domains, static_cast<size_t>(1));
    CHECK_EQ(stats.queue_pairs, static_cast<size_t>(1));
    CHECK_EQ(stats.memory_regions, static_cast<size_t>(1));
    CHECK_EQ(stats.key_slots_in_use, static_cast<size_t>(1));
}

// ---------------------------------------------------------------------------
// 3. Cross-PD stolen R_Key / L_Key must be blocked
// ---------------------------------------------------------------------------

void test_cross_pd_stolen_key_blocked() {
    AccessController guard;
    const uint32_t pd_a = expect_pd(guard);
    const uint32_t qp_a = expect_qp(guard, pd_a);
    const uint32_t pd_b = expect_pd(guard);
    const uint32_t qp_b = expect_qp(guard, pd_b);

    const MrInfo victim =
        expect_register_ok(guard, pd_a, 0x200000, 0x4000, kFullMrAccess);

    // Attacker QP in PD-B replays the victim's R_Key over every op class.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_b, victim.key, 0x200100, 32},
                     RemoteOperation::Read),
                 Status::PdMismatch);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_b, victim.key, 0x200100, 32},
                     RemoteOperation::Write),
                 Status::PdMismatch);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_b, victim.key, 0x200100, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::PdMismatch);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_b, victim.key, 0x200100, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::PdMismatch);

    // Stolen L_Key in a local SGE from the foreign PD is blocked too.
    CHECK_STATUS(guard.validate_local_sge(
                     qp_b, Sge{victim.key, 0x200100, 32}, SgeUsage::LocalWrite),
                 Status::PdMismatch);

    // The legitimate QP in the owning PD is still admitted.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_a, victim.key, 0x200100, 32},
                     RemoteOperation::Write),
                 Status::Ok);

    // Guessed keys: out-of-table index and wrong tag are rejected.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_b, 0x99999900u, 0, 8},
                     RemoteOperation::Read),
                 Status::KeyInvalid);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_b, encode_memory_key(0, 2), 0, 8},
                     RemoteOperation::Read),
                 Status::KeyTagMismatch);
}

// ---------------------------------------------------------------------------
// 4. Deregister + slot reuse: old Key Tag replay must be rejected
// ---------------------------------------------------------------------------

void test_stale_key_tag_replay_after_slot_reuse() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);

    Result<MrInfo> first = guard.register_memory_region(
        MrRegistration{pd, 0x1000, 0x1000,
                       Access::LocalWrite | Access::RemoteRead |
                           Access::RemoteWrite});
    CHECK(first.ok());
    const uint32_t key_old = first.value().key;
    const uint32_t slot_index = key_slot_index(key_old);
    const uint8_t tag_old = key_tag_value(key_old);
    CHECK_EQ(tag_old, static_cast<uint8_t>(1));

    CHECK_STATUS(guard.deregister_memory_region(first.value().id), Status::Ok);

    // The revoked key fails immediately while its slot is free.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, key_old, 0x1000, 8},
                     RemoteOperation::Write),
                 Status::KeyRevoked);

    // Re-register a fresh region; the allocator reuses the same slot and the
    // rolling tag advances, so the old key can never match the new occupant.
    Result<MrInfo> second = guard.register_memory_region(
        MrRegistration{pd, 0x2000, 0x1000,
                       Access::LocalWrite | Access::RemoteRead |
                           Access::RemoteWrite});
    CHECK(second.ok());
    const uint32_t key_new = second.value().key;
    CHECK_EQ(key_slot_index(key_new), slot_index);
    CHECK_EQ(key_tag_value(key_new), static_cast<uint8_t>(tag_old + 1u));
    CHECK(key_old != key_new);

    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, key_old, 0x2000, 8},
                     RemoteOperation::Write),
                 Status::KeyTagMismatch);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, key_old, 0x2000, 8},
                     RemoteOperation::Read),
                 Status::KeyTagMismatch);
    // The newly issued key works on the new region.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, key_new, 0x2000, 8},
                     RemoteOperation::Write),
                 Status::Ok);

    // Info table reflects the deregistered generation.
    CHECK_EQ(guard.memory_region_info(first.value().id).value().state,
             MrState::Deregistered);
}

// ---------------------------------------------------------------------------
// 5. Type-2 MW: cross-QP access blocked; window bounded by parent MR
// ---------------------------------------------------------------------------

void test_type2_mw_cross_qp_blocked() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp_owner = expect_qp(guard, pd);
    const uint32_t qp_other = expect_qp(guard, pd);

    const MrInfo parent =
        expect_register_ok(guard, pd, 0x1000, 0x10000, kFullMrAccess);

    Result<MwInfo> mw_result =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type2});
    CHECK(mw_result.ok());
    const MwInfo mw = mw_result.value();
    CHECK_EQ(mw.state, MwState::Unbound);

    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw.id, parent.id, 0x2000, 0x2000,
                     kRemoteMutationAccess, qp_owner}),
                 Status::Ok);

    const MwInfo bound = guard.memory_window_info(mw.id).value();
    CHECK_EQ(bound.state, MwState::Bound);
    CHECK_EQ(bound.bound_qp_number, qp_owner);

    // The bound QP is admitted inside the window.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_owner, mw.key, 0x2000, 64},
                     RemoteOperation::Write),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_owner, mw.key, 0x2FF8, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_owner, mw.key, 0x3FF0, 16},
                     RemoteOperation::Read),
                 Status::Ok);

    // A different QP in the SAME PD is still rejected by the Type-2 pin.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_other, mw.key, 0x2000, 64},
                     RemoteOperation::Write),
                 Status::QpMismatch);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_other, mw.key, 0x2000, 64},
                     RemoteOperation::Read),
                 Status::QpMismatch);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_other, mw.key, 0x2000, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::QpMismatch);

    // Address lies inside the parent MR but outside the narrower MW range.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_owner, mw.key, 0x4000, 1},
                     RemoteOperation::Read),
                 Status::OutOfBounds);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_owner, mw.key, 0x1FFF, 2},
                     RemoteOperation::Read),
                 Status::OutOfBounds);

    // Binding a window that exceeds the parent MR boundary is rejected.
    const MwInfo over_range =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type2}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     over_range.id, parent.id, 0xF000, 0x3000,
                     Access::RemoteRead, qp_owner}),
                 Status::OutOfBounds);
    // The failed-bind window stays unbound and its key is unusable.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_owner, over_range.key, 0xF000, 8},
                     RemoteOperation::Read),
                 Status::MwNotBound);

    // A window exactly spanning the parent is accepted at the boundary.
    const MwInfo exact =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type1}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     exact.id, parent.id, 0x1000, 0x10000,
                     Access::RemoteRead, 0}),
                 Status::Ok);

    // Type-1 windows are PD-scoped: qp_other may use the read-only window.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_other, exact.key, 0x1000, 32},
                     RemoteOperation::Read),
                 Status::Ok);
    // But the bind-time permission narrowing (RemoteRead only) is enforced.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_other, exact.key, 0x1000, 32},
                     RemoteOperation::Write),
                 Status::PermissionDenied);
}

// ---------------------------------------------------------------------------
// 6. 64-bit address addition wrap and range containment
// ---------------------------------------------------------------------------

void test_address_overflow_and_bounds() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);
    const MrInfo mr =
        expect_register_ok(guard, pd, 0x1000, 0x1000,
                           Access::LocalWrite | Access::RemoteRead |
                               Access::RemoteWrite);

    // Registering a span whose base+length wraps is rejected up front.
    Result<MrInfo> wrapped_registration = guard.register_memory_region(
        MrRegistration{pd, 0xFFFFFFFFFFFFFFF0u, 0x20, Access::LocalWrite});
    CHECK(!wrapped_registration.ok());
    CHECK_EQ(wrapped_registration.status(), Status::AddressOverflow);

    // va + len wrapping the 64-bit space.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, UINT64_MAX, 1},
                     RemoteOperation::Write),
                 Status::AddressOverflow);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0xFFFFFFFFFFFFFFF0u, 0x20},
                     RemoteOperation::Write),
                 Status::AddressOverflow);

    // Containment failures against [0x1000, 0x2000).
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x1000, 0x1001},
                     RemoteOperation::Write),
                 Status::OutOfBounds);  // end 0x2001 past region end
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x0FFF, 0x10},
                     RemoteOperation::Read),
                 Status::OutOfBounds);  // starts before region base
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x1F01, 0x100},
                     RemoteOperation::Write),
                 Status::OutOfBounds);  // end 0x2001 past region end

    // Exact boundaries are admitted.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x1000, 0x1000},
                     RemoteOperation::Read),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x1F00, 0x100},
                     RemoteOperation::Write),
                 Status::Ok);  // [0x1F00, 0x2000) exactly fits
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x1FF0, 0x10},
                     RemoteOperation::Write),
                 Status::Ok);

    // Zero-length transfers are the spec special case: range check skipped.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x123456789ABCDEF0ull, 0},
                     RemoteOperation::Read),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, UINT64_MAX, 0},
                     RemoteOperation::Write),
                 Status::Ok);
    CHECK_STATUS(guard.validate_local_sge(
                     qp, Sge{mr.key, 0xDEADBEEFCAFEull, 0},
                     SgeUsage::LocalWrite),
                 Status::Ok);
}

// ---------------------------------------------------------------------------
// 7. Remote atomics require 8-byte natural alignment
// ---------------------------------------------------------------------------

void test_atomic_alignment() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);
    const MrInfo atomic_mr =
        expect_register_ok(guard, pd, 0x0, 0x10000,
                           Access::LocalWrite | Access::RemoteAtomic);

    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, atomic_mr.key, 0x1001, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::AlignmentError);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, atomic_mr.key, 0x1002, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::AlignmentError);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, atomic_mr.key, 0xFFF9, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::AlignmentError);

    // Naturally aligned addresses pass alignment and range checks.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, atomic_mr.key, 0x1000, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, atomic_mr.key, 0x1008, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, atomic_mr.key, 0xFFF8, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::Ok);  // [0xFFF8, 0x10000) ends exactly at region end

    // Aligned but fully outside the region is still an bounds error.
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, atomic_mr.key, 0x10000, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::OutOfBounds);
}

// ---------------------------------------------------------------------------
// 8. Illegal permission combinations are rejected at registration
// ---------------------------------------------------------------------------

void test_invalid_permission_combination() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);

    CHECK_EQ(guard.register_memory_region(
                 MrRegistration{pd, 0, 4096, Access::RemoteWrite}).status(),
             Status::PermissionCombination);
    CHECK_EQ(guard.register_memory_region(
                 MrRegistration{pd, 0, 4096, Access::RemoteAtomic}).status(),
             Status::PermissionCombination);
    CHECK_EQ(guard.register_memory_region(MrRegistration{
                 pd, 0, 4096,
                 Access::RemoteRead | Access::RemoteWrite |
                     Access::RemoteAtomic}).status(),
             Status::PermissionCombination);
    CHECK_EQ(guard.register_memory_region(MrRegistration{
                 pd, 0, 4096, Access::RemoteRead | Access::RemoteWrite}).status(),
             Status::PermissionCombination);

    // Legal combinations are accepted.
    CHECK(guard.register_memory_region(
              MrRegistration{pd, 0x1000, 4096, Access::RemoteRead}).ok());
    CHECK(guard.register_memory_region(
              MrRegistration{pd, 0x2000, 4096, Access::LocalWrite}).ok());
    CHECK(guard.register_memory_region(MrRegistration{
              pd, 0x3000, 4096,
              Access::LocalWrite | Access::RemoteRead | Access::RemoteWrite |
                  Access::RemoteAtomic}).ok());

    // Unknown / reserved permission bits and bad PD are invalid arguments.
    CHECK_EQ(guard.register_memory_region(
                 MrRegistration{pd, 0, 4096, static_cast<Access>(0x10000u)})
                 .status(),
             Status::InvalidArgument);
    CHECK_EQ(guard.register_memory_region(
                 MrRegistration{pd, 0, 4096, static_cast<Access>(0xFFFFu)})
                 .status(),
             Status::InvalidArgument);
    CHECK_EQ(guard.register_memory_region(
                 MrRegistration{999, 0, 4096, Access::LocalWrite}).status(),
             Status::PdNotFound);
}

// ---------------------------------------------------------------------------
// 9. Permission bit matrix for each operation class
// ---------------------------------------------------------------------------

void test_permission_matrix() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);

    // Remote-read-only MR (legal: no mutation permission).
    const MrInfo read_only =
        expect_register_ok(guard, pd, 0x3000, 0x1000, Access::RemoteRead);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, read_only.key, 0x3000, 8},
                     RemoteOperation::Read),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, read_only.key, 0x3000, 8},
                     RemoteOperation::Write),
                 Status::PermissionDenied);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, read_only.key, 0x3000, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::PermissionDenied);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, read_only.key, 0x3000, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::PermissionDenied);
    CHECK_STATUS(guard.validate_local_sge(
                     qp, Sge{read_only.key, 0x3000, 8}, SgeUsage::LocalWrite),
                 Status::PermissionDenied);
    CHECK_STATUS(guard.validate_local_sge(
                     qp, Sge{read_only.key, 0x3000, 8}, SgeUsage::LocalRead),
                 Status::Ok);

    // Local-write + remote read/write MR, but no atomic permission.
    const MrInfo rw_no_atomic = expect_register_ok(
        guard, pd, 0x4000, 0x1000,
        Access::LocalWrite | Access::RemoteRead | Access::RemoteWrite);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, rw_no_atomic.key, 0x4000, 8},
                     RemoteOperation::Read),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, rw_no_atomic.key, 0x4000, 8},
                     RemoteOperation::Write),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, rw_no_atomic.key, 0x4000, 8},
                     RemoteOperation::CompareAndSwap),
                 Status::PermissionDenied);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, rw_no_atomic.key, 0x4000, 8},
                     RemoteOperation::FetchAndAdd),
                 Status::PermissionDenied);
}

// ---------------------------------------------------------------------------
// 10. MW lifecycle, bind policy and invalidation
// ---------------------------------------------------------------------------

void test_mw_lifecycle_and_bind_policy() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);
    const uint32_t pd_other = expect_pd(guard);
    const uint32_t qp_other_pd = expect_qp(guard, pd_other);

    // Parent MR without MW_BIND cannot host windows.
    const MrInfo plain_parent = expect_register_ok(
        guard, pd, 0x1000, 0x1000,
        Access::LocalWrite | Access::RemoteRead | Access::RemoteWrite);
    const MwInfo mw_no_bind =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type1}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_no_bind.id, plain_parent.id, 0x1000, 0x100,
                     Access::RemoteRead, 0}),
                 Status::MwBindNotAllowed);
    CHECK_EQ(guard.memory_window_info(mw_no_bind.id).value().state,
             MwState::Unbound);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mw_no_bind.key, 0x1000, 8},
                     RemoteOperation::Read),
                 Status::MwNotBound);

    // Bind permissions must be a subset of the parent MR permissions.
    const MrInfo limited_parent = expect_register_ok(
        guard, pd, 0x2000, 0x1000,
        Access::LocalWrite | Access::RemoteRead | Access::MwBind);
    const MwInfo mw_excess =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type1}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_excess.id, limited_parent.id, 0x2000, 0x100,
                     Access::RemoteWrite, 0}),
                 Status::MwPermissionExceedsParent);
    const MwInfo mw_subset =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type1}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_subset.id, limited_parent.id, 0x2000, 0x100,
                     Access::RemoteRead, 0}),
                 Status::Ok);

    const MrInfo parent =
        expect_register_ok(guard, pd, 0x3000, 0x1000, kFullMrAccess);

    // Type-2 bind to a QP in another PD is refused.
    const MwInfo mw_cross_pd =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type2}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_cross_pd.id, parent.id, 0x3000, 0x100,
                     kRemoteMutationAccess, qp_other_pd}),
                 Status::PdMismatch);

    // Type-2 bind to an unknown QP is refused.
    const MwInfo mw_bad_qp =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type2}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_bad_qp.id, parent.id, 0x3000, 0x100,
                     kRemoteMutationAccess, 9999}),
                 Status::QpNotFound);

    // Bind range wrap at bind time.
    const MwInfo mw_wrap =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type1}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_wrap.id, parent.id, 0xFFFFFFFFFFFFFFF0u, 0x20,
                     Access::RemoteRead, 0}),
                 Status::AddressOverflow);

    // Successful Type-2 bind then invalidation revokes the MW key.
    const MwInfo mw_life =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type2}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_life.id, parent.id, 0x3000, 0x100,
                     kRemoteMutationAccess, qp}),
                 Status::Ok);
    CHECK_STATUS(guard.invalidate_memory_window(mw_life.id), Status::Ok);
    CHECK_EQ(guard.memory_window_info(mw_life.id).value().state,
             MwState::Invalidated);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mw_life.key, 0x3000, 8},
                     RemoteOperation::Read),
                 Status::KeyRevoked);
    CHECK_STATUS(guard.invalidate_memory_window(mw_life.id),
                 Status::MwInvalidated);
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_life.id, parent.id, 0x3000, 0x100,
                     Access::RemoteRead, 0}),
                 Status::MwInvalidated);

    // Re-binding an already bound MW is refused.
    const MwInfo mw_double =
        guard.create_memory_window(MwCreateRequest{pd, MwType::Type1}).value();
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_double.id, parent.id, 0x3000, 0x100,
                     Access::RemoteRead, 0}),
                 Status::Ok);
    CHECK_STATUS(guard.bind_memory_window(MwBindRequest{
                     mw_double.id, parent.id, 0x3000, 0x100,
                     Access::RemoteRead, 0}),
                 Status::MwAlreadyBound);

    // A parent MR cannot be deregistered while a bound MW references it.
    CHECK_STATUS(guard.deregister_memory_region(parent.id),
                 Status::ResourceInUse);
    CHECK_STATUS(guard.invalidate_memory_window(mw_double.id), Status::Ok);
    CHECK_STATUS(guard.deregister_memory_region(parent.id), Status::Ok);
    CHECK_STATUS(guard.deregister_memory_region(parent.id),
                 Status::MrNotRegistered);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, parent.key, 0x3000, 8},
                     RemoteOperation::Read),
                 Status::KeyRevoked);
}

// ---------------------------------------------------------------------------
// 11. QP lifecycle and unknown handle lookup
// ---------------------------------------------------------------------------

void test_qp_lifecycle_and_unknown_handles() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);
    const MrInfo mr =
        expect_register_ok(guard, pd, 0x1000, 0x1000, kFullMrAccess);

    CHECK_STATUS(guard.destroy_queue_pair(qp), Status::Ok);
    CHECK_STATUS(guard.destroy_queue_pair(qp), Status::QpNotActive);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0x1000, 8},
                     RemoteOperation::Write),
                 Status::QpNotActive);
    CHECK_STATUS(guard.validate_local_sge(
                     qp, Sge{mr.key, 0x1000, 8}, SgeUsage::LocalWrite),
                 Status::QpNotActive);

    CHECK_EQ(guard.create_queue_pair(9999).status(), Status::PdNotFound);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{12345, mr.key, 0, 8},
                     RemoteOperation::Read),
                 Status::QpNotFound);
    CHECK(!guard.queue_pair_exists(999));
    CHECK(!guard.protection_domain_exists(999));
    CHECK_EQ(guard.memory_region_info(999).status(), Status::MrNotFound);
    CHECK_EQ(guard.memory_window_info(999).status(), Status::MwNotFound);
    CHECK_EQ(guard.protection_domain_info(999).status(), Status::PdNotFound);
    CHECK_EQ(guard.queue_pair_info(999).status(), Status::QpNotFound);
}

// ---------------------------------------------------------------------------
// 12. Zero-length special case keeps authorization but skips range checks
// ---------------------------------------------------------------------------

void test_zero_length_special_case_authorization() {
    AccessController guard;
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);
    const MrInfo mr = expect_register_ok(
        guard, pd, 0x1000, 0x1000,
        Access::LocalWrite | Access::RemoteRead | Access::RemoteWrite);

    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, 0xDEADBEEFCAFEull, 0},
                     RemoteOperation::Read),
                 Status::Ok);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, mr.key, UINT64_MAX, 0},
                     RemoteOperation::Write),
                 Status::Ok);

    const uint32_t pd_other = expect_pd(guard);
    const uint32_t qp_other = expect_qp(guard, pd_other);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp_other, mr.key, 0xDEADBEEFCAFEull, 0},
                     RemoteOperation::Read),
                 Status::PdMismatch);

    const MrInfo read_only =
        expect_register_ok(guard, pd, 0x2000, 0x1000, Access::RemoteRead);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, read_only.key, 0x2000, 0},
                     RemoteOperation::Write),
                 Status::PermissionDenied);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, read_only.key, 0x2000, 0},
                     RemoteOperation::Read),
                 Status::Ok);
}

// ---------------------------------------------------------------------------
// 13. Fixed key-table capacity and slot reuse accounting
// ---------------------------------------------------------------------------

void test_key_table_capacity_and_reuse() {
    GuardConfig config;
    config.max_key_slots = 3;
    AccessController guard(config);
    const uint32_t pd = expect_pd(guard);
    const uint32_t qp = expect_qp(guard, pd);

    CHECK(guard.register_memory_region(
              MrRegistration{pd, 0x1000, 0x100, Access::LocalWrite}).ok());
    CHECK(guard.register_memory_region(
              MrRegistration{pd, 0x2000, 0x100, Access::LocalWrite}).ok());
    CHECK(guard.register_memory_region(
              MrRegistration{pd, 0x3000, 0x100, Access::LocalWrite}).ok());

    Result<MrInfo> fourth = guard.register_memory_region(
        MrRegistration{pd, 0x4000, 0x100, Access::LocalWrite});
    CHECK(!fourth.ok());
    CHECK_EQ(fourth.status(), Status::CapacityExceeded);

    const Statistics stats_full = guard.statistics();
    CHECK_EQ(stats_full.key_slots_total, static_cast<size_t>(3));
    CHECK_EQ(stats_full.key_slots_in_use, static_cast<size_t>(3));

    const uint32_t key_first = guard.memory_region_info(1).value().key;
    CHECK_STATUS(guard.deregister_memory_region(1), Status::Ok);

    Result<MrInfo> fifth = guard.register_memory_region(
        MrRegistration{pd, 0x5000, 0x100,
                       Access::LocalWrite | Access::RemoteWrite});
    CHECK(fifth.ok());
    CHECK_EQ(key_slot_index(fifth.value().key), key_slot_index(key_first));
    CHECK_EQ(key_tag_value(fifth.value().key),
             static_cast<uint8_t>(key_tag_value(key_first) + 1u));
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, key_first, 0x1000, 8},
                     RemoteOperation::Write),
                 Status::KeyTagMismatch);
    CHECK_STATUS(guard.validate_remote_operation(
                     RemoteRequest{qp, fifth.value().key, 0x5000, 8},
                     RemoteOperation::Write),
                 Status::Ok);
}

struct TestCase {
    const char* name;
    void (*function)();
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"key codec 24-bit index + 8-bit tag", test_key_codec_layout},
        {"MR register and all operations allowed",
         test_mr_register_and_operations_allowed},
        {"cross-PD stolen R_Key/L_Key blocked",
         test_cross_pd_stolen_key_blocked},
        {"stale Key Tag replay after slot reuse rejected",
         test_stale_key_tag_replay_after_slot_reuse},
        {"Type-2 MW cross-QP and parent bounds",
         test_type2_mw_cross_qp_blocked},
        {"64-bit address wrap and range containment",
         test_address_overflow_and_bounds},
        {"atomic 8-byte alignment enforced", test_atomic_alignment},
        {"illegal permission combination rejected",
         test_invalid_permission_combination},
        {"permission bit matrix", test_permission_matrix},
        {"MW lifecycle and bind policy", test_mw_lifecycle_and_bind_policy},
        {"QP lifecycle and unknown handles",
         test_qp_lifecycle_and_unknown_handles},
        {"zero-length special case authorization",
         test_zero_length_special_case_authorization},
        {"key table capacity and reuse accounting",
         test_key_table_capacity_and_reuse},
    };

    const int total = static_cast<int>(sizeof(tests) / sizeof(tests[0]));
    int failed_cases = 0;

    for (const TestCase& test : tests) {
        const int checks_before = g_checks;
        const int failures_before = g_failures;
        std::printf("[ RUN  ] %s\n", test.name);
        test.function();
        const int case_checks = g_checks - checks_before;
        const int case_failures = g_failures - failures_before;
        if (case_failures == 0) {
            std::printf("[ PASS ] %s (%d checks)\n", test.name, case_checks);
        } else {
            ++failed_cases;
            std::printf("[ FAIL ] %s (%d/%d checks failed)\n", test.name,
                        case_failures, case_checks);
        }
    }

    std::printf("\n========================================\n");
    std::printf("rdma_guard tests: %d checks, %d failures; %d/%d cases passed\n",
                g_checks, g_failures, total - failed_cases, total);
    return g_failures == 0 ? 0 : 1;
}
